// The VST3 adapter against an in-process fake host: the factory and class information, the
// component's buses and arrangements, the controller's parameters (table and hidden MIDI
// controllers), processing with parameter queues, events both ways, transport and silence flags,
// state with stream attributes, edits to the component handler, and the view.

#include <keel/examples/reference_chain.hpp>
#include <keel/formats/vst3/plugin.hpp>
#if KEEL_HAS_UI
#include <keel/base/file.hpp>
#include <keel/base/path.hpp>
#include <keel/examples/reference_chain_editor.hpp>
#include <keel/ui/bind/binding.hpp>
#include <keel/ui/platform/window.hpp>
#include <keel/ui/widgets/text_field.hpp>
#include <pluginterfaces/base/keycodes.h>
#include <windows.h>

#include "../../testing/host_frame.hpp"

#include <filesystem>
#include <span>
#include <system_error>
#endif
#include <keel/processor/testing/control_tick_model.hpp>
#include <keel/processor/testing/gain_model.hpp>
#include <keel/processor/testing/sidechain_model.hpp>

#include "../src/main_thread.hpp" // the UI-thread tick, which the tests below observe
#if KEEL_OS_WINDOWS
#include <windows.h>
#endif
#include <atomic>
#include <chrono>
#include <cstdio>
#include <functional>
#include <memory>
#include <thread>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <pluginterfaces/base/ibstream.h>
#include <pluginterfaces/gui/iplugview.h>
#include <pluginterfaces/gui/iplugviewcontentscalesupport.h>
#include <pluginterfaces/vst/ivstattributes.h>
#include <pluginterfaces/vst/ivstaudioprocessor.h>
#include <pluginterfaces/vst/ivstcomponent.h>
#include <pluginterfaces/vst/ivsteditcontroller.h>
#include <pluginterfaces/vst/ivstevents.h>
#include <pluginterfaces/vst/ivsthostapplication.h>
#include <pluginterfaces/vst/ivstmidicontrollers.h>
#include <pluginterfaces/vst/ivstnoteexpression.h>
#include <pluginterfaces/vst/ivstparameterchanges.h>
#include <pluginterfaces/vst/ivstphysicalui.h>
#include <pluginterfaces/vst/ivstprocesscontext.h>
#include <pluginterfaces/vst/ivstunits.h>
#include <pluginterfaces/vst/vstpresetkeys.h>
#include <pluginterfaces/vst/vstspeaker.h>

#include <keel/base/log.hpp>

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

using namespace keel;
using keel::processor::testing::ControlTickModel;
using keel::processor::testing::GainModel;
namespace fv = keel::formats::vst3;
namespace St = Steinberg;
namespace Vst = Steinberg::Vst;

namespace {

// ---- fake host objects (stack-owned: reference counts are cosmetic) ------------------------------------

template <class Derived, class... Interfaces>
class HostObject : public Interfaces... {
public:
    // Linux and macOS warn about a polymorphic class without a virtual destructor; these objects live on
    // the stack and are never deleted through an interface, so the virtual destructor costs nothing.
    virtual ~HostObject() = default;
    St::tresult PLUGIN_API queryInterface(const St::TUID requested, void** obj) override {
        if (obj == nullptr) {
            return St::kInvalidArgument;
        }
        *obj = nullptr;
        if (St::FUnknownPrivate::iidEqual(requested, St::FUnknown::iid)) {
            *obj = firstInterface();
            ++refs;
            return St::kResultOk;
        }
        return static_cast<Derived*>(this)->query(requested, obj) ? (++refs, St::kResultOk) : St::kNoInterface;
    }
    St::uint32 PLUGIN_API addRef() override { return ++refs; }
    St::uint32 PLUGIN_API release() override { return refs > 0 ? --refs : 0; }
    St::uint32 refs = 1;

protected:
    template <class I>
    [[nodiscard]] bool match(const St::TUID requested, void** obj) {
        if (St::FUnknownPrivate::iidEqual(requested, I::iid)) {
            *obj = static_cast<I*>(this);
            return true;
        }
        return false;
    }

private:
    St::FUnknown* firstInterface() { return static_cast<std::tuple_element_t<0, std::tuple<Interfaces...>>*>(this); }
};

class HostApp final : public HostObject<HostApp, Vst::IHostApplication> {
public:
    bool query(const St::TUID requested, void** obj) { return match<Vst::IHostApplication>(requested, obj); }
    St::tresult PLUGIN_API getName(Vst::String128 name) override {
        const char16_t* text = u"Keel fake host";
        std::size_t i = 0;
        for (; text[i] != 0; ++i) {
            name[i] = text[i];
        }
        name[i] = 0;
        return St::kResultOk;
    }
    St::tresult PLUGIN_API createInstance(St::TUID, St::TUID, void**) override { return St::kNotImplemented; }
};

class Handler final : public HostObject<Handler, Vst::IComponentHandler, Vst::IComponentHandler2> {
public:
    bool query(const St::TUID requested, void** obj) { return match<Vst::IComponentHandler>(requested, obj) || match<Vst::IComponentHandler2>(requested, obj); }
    St::tresult PLUGIN_API beginEdit(Vst::ParamID id) override {
        ++begins;
        lastId = id;
        return St::kResultOk;
    }
    St::tresult PLUGIN_API performEdit(Vst::ParamID id, Vst::ParamValue value) override {
        ++performs;
        lastId = id;
        lastValue = value;
        edits.emplace_back(id, value);
        return St::kResultOk;
    }
    St::tresult PLUGIN_API endEdit(Vst::ParamID id) override {
        ++ends;
        lastId = id;
        return St::kResultOk;
    }
    St::tresult PLUGIN_API restartComponent(St::int32 flags) override {
        ++restarts;
        lastRestartFlags = flags;
        return St::kResultOk;
    }
    St::tresult PLUGIN_API setDirty(St::TBool state) override {
        dirty = state != 0;
        ++dirtyCalls;
        return St::kResultOk;
    }
    St::tresult PLUGIN_API requestOpenEditor(St::FIDString) override { return St::kResultOk; }
    St::tresult PLUGIN_API startGroupEdit() override { return St::kResultOk; }
    St::tresult PLUGIN_API finishGroupEdit() override { return St::kResultOk; }

    int begins = 0;
    int performs = 0;
    int ends = 0;
    int restarts = 0;
    int dirtyCalls = 0;
    bool dirty = false;
    St::int32 lastRestartFlags = 0;
    Vst::ParamID lastId = 0;
    Vst::ParamValue lastValue = -1.0;
    std::vector<std::pair<Vst::ParamID, Vst::ParamValue>> edits; ///< every performEdit, in order
};

/// Attributes carrying only the state type.
class Attributes final : public HostObject<Attributes, Vst::IAttributeList> {
public:
    bool query(const St::TUID requested, void** obj) { return match<Vst::IAttributeList>(requested, obj); }
    St::tresult PLUGIN_API setInt(AttrID, St::int64) override { return St::kResultOk; }
    St::tresult PLUGIN_API getInt(AttrID, St::int64&) override { return St::kResultFalse; }
    St::tresult PLUGIN_API setFloat(AttrID, double) override { return St::kResultOk; }
    St::tresult PLUGIN_API getFloat(AttrID, double&) override { return St::kResultFalse; }
    St::tresult PLUGIN_API setString(AttrID, const Vst::TChar*) override { return St::kResultOk; }
    St::tresult PLUGIN_API getString(AttrID id, Vst::TChar* string, St::uint32 sizeInBytes) override {
        if (std::strcmp(id, Vst::PresetAttributes::kStateType) != 0 || stateType == nullptr) {
            return St::kResultFalse;
        }
        std::size_t i = 0;
        for (; stateType[i] != '\0' && (i + 1) * sizeof(Vst::TChar) < sizeInBytes; ++i) {
            string[i] = static_cast<Vst::TChar>(stateType[i]);
        }
        string[i] = 0;
        return St::kResultOk;
    }
    St::tresult PLUGIN_API setBinary(AttrID, const void*, St::uint32) override { return St::kResultOk; }
    St::tresult PLUGIN_API getBinary(AttrID, const void*&, St::uint32&) override { return St::kResultFalse; }
    const char* stateType = nullptr;
};

class MemoryStream final : public HostObject<MemoryStream, St::IBStream, Vst::IStreamAttributes> {
public:
    bool query(const St::TUID requested, void** obj) {
        return match<St::IBStream>(requested, obj) || (withAttributes && match<Vst::IStreamAttributes>(requested, obj));
    }
    St::tresult PLUGIN_API read(void* buffer, St::int32 numBytes, St::int32* numBytesRead) override {
        const std::size_t available = bytes.size() - position;
        const std::size_t n = std::min<std::size_t>(available, static_cast<std::size_t>(std::max(numBytes, 0)));
        const std::size_t chunk = shortReads ? std::min<std::size_t>(n, 7) : n; // hosts read in odd pieces
        std::memcpy(buffer, bytes.data() + position, chunk);
        position += chunk;
        if (numBytesRead != nullptr) {
            *numBytesRead = static_cast<St::int32>(chunk);
        }
        return St::kResultOk;
    }
    St::tresult PLUGIN_API write(void* buffer, St::int32 numBytes, St::int32* numBytesWritten) override {
        const std::size_t chunk = shortReads ? std::min<std::size_t>(static_cast<std::size_t>(numBytes), 5) : static_cast<std::size_t>(numBytes);
        const auto* data = static_cast<const std::byte*>(buffer);
        bytes.insert(bytes.begin() + static_cast<std::ptrdiff_t>(position), data, data + chunk);
        position += chunk;
        if (numBytesWritten != nullptr) {
            *numBytesWritten = static_cast<St::int32>(chunk);
        }
        return St::kResultOk;
    }
    St::tresult PLUGIN_API seek(St::int64 pos, St::int32 mode, St::int64* result) override {
        if (mode == kIBSeekSet) {
            position = static_cast<std::size_t>(pos);
        } else if (mode == kIBSeekCur) {
            position += static_cast<std::size_t>(pos);
        } else {
            position = bytes.size() + static_cast<std::size_t>(pos);
        }
        if (result != nullptr) {
            *result = static_cast<St::int64>(position);
        }
        return St::kResultOk;
    }
    St::tresult PLUGIN_API tell(St::int64* pos) override {
        if (pos != nullptr) {
            *pos = static_cast<St::int64>(position);
        }
        return St::kResultOk;
    }
    St::tresult PLUGIN_API getFileName(Vst::String128 name) override {
        name[0] = 0;
        return St::kResultFalse;
    }
    Vst::IAttributeList* PLUGIN_API getAttributes() override { return &attributes; }

    std::vector<std::byte> bytes;
    std::size_t position = 0;
    bool shortReads = false;
    bool withAttributes = false;
    Attributes attributes;
};

class ValueQueue final : public HostObject<ValueQueue, Vst::IParamValueQueue> {
public:
    bool query(const St::TUID requested, void** obj) { return match<Vst::IParamValueQueue>(requested, obj); }
    Vst::ParamID PLUGIN_API getParameterId() override { return id; }
    St::int32 PLUGIN_API getPointCount() override { return static_cast<St::int32>(points.size()); }
    St::tresult PLUGIN_API getPoint(St::int32 index, St::int32& sampleOffset, Vst::ParamValue& value) override {
        if (index < 0 || static_cast<std::size_t>(index) >= points.size()) {
            return St::kResultFalse;
        }
        sampleOffset = points[static_cast<std::size_t>(index)].first;
        value = points[static_cast<std::size_t>(index)].second;
        return St::kResultOk;
    }
    St::tresult PLUGIN_API addPoint(St::int32 sampleOffset, Vst::ParamValue value, St::int32& index) override {
        points.emplace_back(sampleOffset, value);
        index = static_cast<St::int32>(points.size() - 1);
        return St::kResultOk;
    }
    Vst::ParamID id = 0;
    std::vector<std::pair<St::int32, Vst::ParamValue>> points;
};

class ParamChanges final : public HostObject<ParamChanges, Vst::IParameterChanges> {
public:
    bool query(const St::TUID requested, void** obj) { return match<Vst::IParameterChanges>(requested, obj); }
    St::int32 PLUGIN_API getParameterCount() override { return static_cast<St::int32>(queues.size()); }
    Vst::IParamValueQueue* PLUGIN_API getParameterData(St::int32 index) override {
        return index >= 0 && static_cast<std::size_t>(index) < queues.size() ? &queues[static_cast<std::size_t>(index)] : nullptr;
    }
    Vst::IParamValueQueue* PLUGIN_API addParameterData(const Vst::ParamID& id, St::int32& index) override {
        for (std::size_t i = 0; i < queues.size(); ++i) {
            if (queues[i].id == id) {
                index = static_cast<St::int32>(i);
                return &queues[i];
            }
        }
        if (queues.size() == queues.capacity()) {
            return nullptr;
        }
        queues.emplace_back();
        queues.back().id = id;
        index = static_cast<St::int32>(queues.size() - 1);
        return &queues.back();
    }
    ValueQueue& add(Vst::ParamID id, St::int32 offset, Vst::ParamValue value) {
        St::int32 index = 0;
        auto* queue = static_cast<ValueQueue*>(addParameterData(id, index));
        queue->points.emplace_back(offset, value);
        return *queue;
    }
    ParamChanges() { queues.reserve(64); }
    std::vector<ValueQueue> queues;
};

class EventList final : public HostObject<EventList, Vst::IEventList> {
public:
    bool query(const St::TUID requested, void** obj) { return match<Vst::IEventList>(requested, obj); }
    St::int32 PLUGIN_API getEventCount() override { return static_cast<St::int32>(events.size()); }
    St::tresult PLUGIN_API getEvent(St::int32 index, Vst::Event& e) override {
        if (index < 0 || static_cast<std::size_t>(index) >= events.size()) {
            return St::kResultFalse;
        }
        e = events[static_cast<std::size_t>(index)];
        return St::kResultOk;
    }
    St::tresult PLUGIN_API addEvent(Vst::Event& e) override {
        if (events.size() == events.capacity()) {
            return St::kResultFalse;
        }
        events.push_back(e);
        return St::kResultOk;
    }
    EventList() { events.reserve(256); }
    std::vector<Vst::Event> events;
};

/// Records what the model saw: event kinds, expression values, the transport, constant masks.
class ProbeModel : public processor::ModelBase {
public:
    static const params::Table& table() {
        static const params::Table kTable = [] {
            params::Table::Builder builder;
            builder.group("Probe");
            builder.add(params::Spec{.id = params::Id::of("probe.level"),
                                     .name = "Level",
                                     .shortName = "Lvl",
                                     .unit = "",
                                     .mapping = params::Mapping::linear(0.0f, 1.0f),
                                     .defaultPlain = 0.5f,
                                     .smoothing = {params::Smoothing::None, 0.0f},
                                     .flags = params::Automatable});
            return builder.build();
        }();
        return kTable;
    }
    static const processor::Spec& spec() {
        static constexpr audio::ChannelLayout kLayouts[] = {audio::ChannelLayout::stereo(), audio::ChannelLayout::mono()};
        static constexpr processor::BusSpec kBuses[] = {
            processor::BusSpec{"out", processor::BusDirection::Output, processor::BusKind::Main, std::span<const audio::ChannelLayout>(kLayouts),
                               false, processor::BusSpec::kNoPair},
        };
        static constexpr processor::NotePortSpec kNotePorts[] = {
            processor::NotePortSpec{"notes", processor::BusDirection::Input, processor::DialectEvents | processor::DialectMidi1,
                                    processor::DialectEvents},
            processor::NotePortSpec{"notes out", processor::BusDirection::Output, processor::DialectEvents, processor::DialectEvents},
        };
        static const processor::Spec kSpec = [] {
            processor::Spec spec;
            spec.id = "org.keel.testing.probe";
            spec.name = "Probe";
            spec.vendor = "Keel";
            spec.version = processor::Version{1, 2, 3};
            spec.categories = processor::CategoryInstrument | processor::CategorySynthesizer;
            spec.buses = std::span<const processor::BusSpec>(kBuses);
            spec.notePorts = std::span<const processor::NotePortSpec>(kNotePorts);
            spec.parameters = &table();
            spec.stateSchema = state::Schema{"probe", 1};
            spec.controlInterval = 32;
            return spec;
        }();
        return kSpec;
    }

    base::Status configure(const processor::Configure& configure) {
        levelIndex_ = table().indexOf(params::Id::of("probe.level")).value_or(0);
        configuredChannels = configure.buses.empty() ? 0 : configure.buses[0].layout.channelCount();
        return {};
    }
    void activate() noexcept {}
    void deactivate() noexcept {}
    void reset() noexcept {}
    processor::ProcessStatus process(processor::Block& block) noexcept {
        ++blocks;
        lastLevel = block.lane(levelIndex_).last();
        for (std::uint32_t c = 0; c < block.outputs[0].audio.numChannels(); ++c) {
            for (base::Frames f = 0; f < block.frames; ++f) {
                block.outputs[0].audio.at(c, f) = c == 0 ? lastLevel : 0.0f;
            }
        }
        if (block.outputs[0].audio.numChannels() > 1) {
            block.outputs[0].constantMask = processor::markConstant(0, 1); // channel 1 is constant zero
        }
        if (block.transport != nullptr) {
            lastBpm = block.transport->bpm;
            lastPlaying = block.transport->playing;
            lastPpq = block.transport->ppqPosition;
            lastSamplePosition = block.transport->samplePosition;
            lastHasPosition = block.transport->hasPosition;
            lastHasMusicalPosition = block.transport->hasMusicalPosition;
            lastHasBarPosition = block.transport->hasBarPosition;
            lastBarStartPpq = block.transport->barStartPpq;
        }
        lastPosition = block.position;
        lastFlags = block.flags;
        eventCount = 0;
        for (const events::Event& e : *block.eventsIn) {
            if (eventCount < 32) {
                kinds[eventCount] = e.kind;
                frames[eventCount] = e.frame;
                values[eventCount] = e.kind == events::EventKind::NoteExpression ? e.expression.value
                                     : e.kind == events::EventKind::Midi1 ? static_cast<double>(e.midi1.bytes[0]) * 65536.0 + e.midi1.bytes[1] * 256.0 + e.midi1.bytes[2]
                                     : e.kind == events::EventKind::NoteOn ? e.noteOn.note.id
                                                                             : 0.0;
                expressionKinds[eventCount] = e.kind == events::EventKind::NoteExpression ? e.expression.kind : events::ExpressionKind::Volume;
            }
            ++eventCount;
            if (e.kind == events::EventKind::NoteOn && block.eventsOut != nullptr) {
                // Echo: a note on out one octave up, and a controller message.
                events::NoteId id = e.noteOn.note;
                id.key = static_cast<std::int16_t>(id.key + 12);
                static_cast<void>(block.eventsOut->push(events::Event::makeNoteOn(e.frame, id, 0.75f)));
                static_cast<void>(block.eventsOut->push(events::Event::makeMidi1(e.frame, 0xB0, 74, 100, 3)));
                static_cast<void>(block.eventsOut->push(events::Event::makeExpression(e.frame, id, events::ExpressionKind::Tuning, 12.0)));
            }
        }
        return processor::ProcessStatus::Continue;
    }
    void flush(const events::Stream& in, events::Stream&) noexcept {
        ++flushes;
        flushedEvents += in.size();
    }
    void save(state::Tree& tree, processor::StateContext context) const {
        tree.set("blocks", static_cast<std::int64_t>(blocks));
        tree.set("context", static_cast<std::int64_t>(context));
    }
    base::Status load(const state::Tree& tree, processor::StateContext context) {
        loadedBlocks = static_cast<std::uint64_t>(tree.get<std::int64_t>("blocks", 0));
        loadedContext = context;
        ++loads;
        return {};
    }
    base::Frames latency() const noexcept { return 0; }
    base::Frames tail() const noexcept { return 0; }

    std::uint32_t configuredChannels = 0;
    std::uint64_t blocks = 0;
    float lastLevel = 0.0f;
    double lastBpm = 0.0;
    bool lastPlaying = false;
    double lastPpq = -1.0;
    bool lastHasPosition = false;
    bool lastHasMusicalPosition = true;  ///< true, so a test that expects false cannot pass by default
    bool lastHasBarPosition = true;
    double lastBarStartPpq = -1.0;
    base::SamplePosition lastSamplePosition = -1;
    base::SamplePosition lastPosition = -1;
    std::uint32_t lastFlags = 0;
    std::uint32_t eventCount = 0;
    events::EventKind kinds[32] = {};
    base::Frames frames[32] = {};
    double values[32] = {};
    events::ExpressionKind expressionKinds[32] = {};
    std::uint32_t flushes = 0;
    std::uint32_t flushedEvents = 0;
    std::uint64_t loadedBlocks = 0;
    processor::StateContext loadedContext = processor::StateContext::Project;
    std::uint32_t loads = 0;

private:
    std::uint32_t levelIndex_ = 0;
};

static_assert(processor::Model<ProbeModel>);

/// The probe with its note port taking a channel's bend and pressure as raw MIDI 1.0 only (ADR-0055).
class RawVoiceProbeModel : public ProbeModel {
public:
    static const processor::Spec& spec() {
        static constexpr processor::NotePortSpec kNotePorts[] = {
            processor::NotePortSpec{"notes", processor::BusDirection::Input, processor::DialectEvents | processor::DialectMidi1,
                                    processor::DialectEvents, processor::ChannelVoice::RawOnly},
            processor::NotePortSpec{"notes out", processor::BusDirection::Output, processor::DialectEvents, processor::DialectEvents},
        };
        static const processor::Spec kSpec = [] {
            processor::Spec s = ProbeModel::spec();
            s.id = "org.keel.testing.probe-raw-voice";
            s.notePorts = std::span<const processor::NotePortSpec>(kNotePorts);
            return s;
        }();
        return kSpec;
    }
};

/// The probe with its note port declaring a twelve-semitone range for the tuning made from a bend (ADR-0055).
class WideBendProbeModel : public ProbeModel {
public:
    static const processor::Spec& spec() {
        static constexpr processor::NotePortSpec kNotePorts[] = {
            processor::NotePortSpec{"notes", processor::BusDirection::Input, processor::DialectEvents | processor::DialectMidi1,
                                    processor::DialectEvents, processor::ChannelVoice::FormatDefault, 12.0f},
            processor::NotePortSpec{"notes out", processor::BusDirection::Output, processor::DialectEvents, processor::DialectEvents},
        };
        static const processor::Spec kSpec = [] {
            processor::Spec s = ProbeModel::spec();
            s.id = "org.keel.testing.probe-wide-bend";
            s.notePorts = std::span<const processor::NotePortSpec>(kNotePorts);
            return s;
        }();
        return kSpec;
    }
};

static_assert(processor::Model<RawVoiceProbeModel>);
static_assert(processor::Model<WideBendProbeModel>);

/// One plug-in object with the interfaces the tests drive.
struct Rig {
    St::FUnknown* object = nullptr;
    Vst::IComponent* component = nullptr;
    Vst::IAudioProcessor* processor = nullptr;
    Vst::IEditController* controller = nullptr;
    HostApp host;
    Handler handler;

    explicit Rig(const fv::Definition& definition) {
        object = fv::createPluginObject(definition);
        if (object == nullptr) {
            return;
        }
        static_cast<void>(object->queryInterface(Vst::IComponent::iid, reinterpret_cast<void**>(&component)));
        static_cast<void>(object->queryInterface(Vst::IAudioProcessor::iid, reinterpret_cast<void**>(&processor)));
        static_cast<void>(object->queryInterface(Vst::IEditController::iid, reinterpret_cast<void**>(&controller)));
    }
    ~Rig() {
        if (controller != nullptr) {
            controller->release();
        }
        if (processor != nullptr) {
            processor->release();
        }
        if (component != nullptr) {
            component->terminate();
            component->release();
        }
        if (object != nullptr) {
            object->release();
        }
    }
    [[nodiscard]] bool ok() const noexcept { return object != nullptr && component != nullptr && processor != nullptr && controller != nullptr; }
    [[nodiscard]] processor::Instance& instance() { return *fv::instanceOf(object); }

    bool start(double sampleRate, St::int32 maxFrames, St::int32 sampleSize = Vst::kSample32) {
        if (component->initialize(&host) != St::kResultOk) {
            return false;
        }
        static_cast<void>(controller->setComponentHandler(&handler));
        Vst::ProcessSetup setup{Vst::kRealtime, sampleSize, maxFrames, sampleRate};
        return processor->setupProcessing(setup) == St::kResultOk && component->setActive(1) == St::kResultOk && processor->setProcessing(1) == St::kResultOk;
    }

    [[nodiscard]] Vst::ParamID paramId(int index) {
        Vst::ParameterInfo info{};
        static_cast<void>(controller->getParameterInfo(index, info));
        return info.id;
    }
};

std::string ascii(const Vst::TChar* text) {
    std::string out;
    for (std::size_t i = 0; text[i] != 0 && i < 128; ++i) {
        out.push_back(static_cast<char>(text[i]));
    }
    return out;
}

void setString(Vst::String128 out, const char* text) {
    std::size_t i = 0;
    for (; text[i] != '\0' && i < 127; ++i) {
        out[i] = static_cast<Vst::TChar>(text[i]);
    }
    out[i] = 0;
}

/// A process call over stack buffers.
struct Block {
    static constexpr St::int32 kFrames = 64;
    float in[2][kFrames]{};
    float out[2][kFrames]{};
    float* inPointers[2] = {in[0], in[1]};
    float* outPointers[2] = {out[0], out[1]};
    Vst::AudioBusBuffers inBus;
    Vst::AudioBusBuffers outBus;
    ParamChanges params;
    ParamChanges outParams;
    EventList events;
    EventList outEvents;
    Vst::ProcessContext context{};
    Vst::ProcessData data;

    Block(bool withInput, St::int32 channels = 2) {
        inBus.numChannels = withInput ? channels : 0;
        inBus.channelBuffers32 = inPointers;
        inBus.silenceFlags = 0;
        outBus.numChannels = channels;
        outBus.channelBuffers32 = outPointers;
        outBus.silenceFlags = 0;
        data.processMode = Vst::kRealtime;
        data.symbolicSampleSize = Vst::kSample32;
        data.numSamples = kFrames;
        data.numInputs = withInput ? 1 : 0;
        data.numOutputs = 1;
        data.inputs = &inBus;
        data.outputs = &outBus;
        data.inputParameterChanges = &params;
        data.outputParameterChanges = &outParams;
        data.inputEvents = &events;
        data.outputEvents = &outEvents;
        data.processContext = nullptr;
        for (St::int32 f = 0; f < kFrames; ++f) {
            in[0][f] = static_cast<float>(f) / 128.0f;
            in[1][f] = -static_cast<float>(f) / 128.0f;
        }
    }
};

/// The same call over the doubles a host running a 64-bit chain hands out.
struct WideBlock {
    static constexpr St::int32 kFrames = Block::kFrames;
    double in[2][kFrames]{};
    double out[2][kFrames]{};
    double* inPointers[2] = {in[0], in[1]};
    double* outPointers[2] = {out[0], out[1]};
    Vst::AudioBusBuffers inBus;
    Vst::AudioBusBuffers outBus;
    ParamChanges params;
    ParamChanges outParams;
    EventList events;
    EventList outEvents;
    Vst::ProcessData data;

    explicit WideBlock(bool withInput, St::int32 channels = 2) {
        inBus.numChannels = withInput ? channels : 0;
        inBus.channelBuffers64 = inPointers;
        inBus.silenceFlags = 0;
        outBus.numChannels = channels;
        outBus.channelBuffers64 = outPointers;
        outBus.silenceFlags = 0;
        data.processMode = Vst::kRealtime;
        data.symbolicSampleSize = Vst::kSample64;
        data.numSamples = kFrames;
        data.numInputs = withInput ? 1 : 0;
        data.numOutputs = 1;
        data.inputs = &inBus;
        data.outputs = &outBus;
        data.inputParameterChanges = &params;
        data.outputParameterChanges = &outParams;
        data.inputEvents = &events;
        data.outputEvents = &outEvents;
        data.processContext = nullptr;
        for (St::int32 f = 0; f < kFrames; ++f) {
            in[0][f] = static_cast<double>(f) / 128.0;
            in[1][f] = -static_cast<double>(f) / 128.0;
            // What the host had here last block. A converted output must leave none of it.
            out[0][f] = 99.0;
            out[1][f] = 99.0;
        }
    }
};

} // namespace

KEEL_TEST(vst3_factory_describes_the_class) {
    fv::Definition& definition = fv::definitionFor<GainModel>();
    KEEL_CHECK_EQ(definition.versionText, std::string("1.0.0"));
    KEEL_CHECK_EQ(definition.subCategories, std::string("Fx|Tools"));
    St::TUID again{};
    fv::classIdFor(GainModel::spec().id, again);
    KEEL_CHECK(St::FUnknownPrivate::iidEqual(again, definition.classId));
    St::TUID other{};
    fv::classIdFor("org.keel.testing.other", other);
    KEEL_CHECK_FALSE(St::FUnknownPrivate::iidEqual(other, definition.classId));

    St::IPluginFactory* factory = fv::createFactory(definition);
    KEEL_REQUIRE(factory != nullptr);
    St::PFactoryInfo factoryInfo{};
    KEEL_CHECK_EQ(factory->getFactoryInfo(&factoryInfo), St::kResultOk);
    KEEL_CHECK_EQ(std::string(factoryInfo.vendor), std::string("Keel"));
    KEEL_CHECK((factoryInfo.flags & St::PFactoryInfo::kUnicode) != 0);
    KEEL_CHECK_EQ(factory->countClasses(), 1);
    St::PClassInfo info{};
    KEEL_CHECK_EQ(factory->getClassInfo(0, &info), St::kResultOk);
    KEEL_CHECK_EQ(std::string(info.category), std::string(kVstAudioEffectClass));
    KEEL_CHECK_EQ(std::string(info.name), std::string("Keel Gain"));
    KEEL_CHECK_EQ(info.cardinality, static_cast<St::int32>(St::PClassInfo::kManyInstances));
    KEEL_CHECK(St::FUnknownPrivate::iidEqual(info.cid, definition.classId));
    KEEL_CHECK(factory->getClassInfo(1, &info) != St::kResultOk);

    St::IPluginFactory2* factory2 = nullptr;
    KEEL_REQUIRE_EQ(factory->queryInterface(St::IPluginFactory2::iid, reinterpret_cast<void**>(&factory2)), St::kResultOk);
    St::PClassInfo2 info2{};
    KEEL_CHECK_EQ(factory2->getClassInfo2(0, &info2), St::kResultOk);
    KEEL_CHECK_EQ(std::string(info2.subCategories), std::string("Fx|Tools"));
    KEEL_CHECK_EQ(std::string(info2.version), std::string("1.0.0"));
    KEEL_CHECK_EQ(std::string(info2.sdkVersion), std::string(kVstVersionString));
    factory2->release();
    St::IPluginFactory3* factory3 = nullptr;
    KEEL_REQUIRE_EQ(factory->queryInterface(St::IPluginFactory3::iid, reinterpret_cast<void**>(&factory3)), St::kResultOk);
    St::PClassInfoW infoW{};
    KEEL_CHECK_EQ(factory3->getClassInfoUnicode(0, &infoW), St::kResultOk);
    KEEL_CHECK_EQ(ascii(infoW.name), std::string("Keel Gain"));
    KEEL_CHECK_EQ(ascii(infoW.vendor), std::string("Keel"));
    KEEL_CHECK_EQ(factory3->setHostContext(nullptr), St::kResultOk);
    factory3->release();

    void* object = nullptr;
    KEEL_CHECK(factory->createInstance(other, Vst::IComponent::iid, &object) != St::kResultOk);
    KEEL_CHECK(object == nullptr);
    KEEL_REQUIRE_EQ(factory->createInstance(definition.classId, Vst::IComponent::iid, &object), St::kResultOk);
    KEEL_REQUIRE(object != nullptr);
    auto* component = static_cast<Vst::IComponent*>(object);
    void* controller = nullptr;
    KEEL_CHECK_EQ(component->queryInterface(Vst::IEditController::iid, &controller), St::kResultOk);
    void* midi = nullptr;
    KEEL_CHECK_EQ(component->queryInterface(Vst::IMidiMapping::iid, &midi), St::kResultOk);
    void* units = nullptr;
    KEEL_CHECK_EQ(component->queryInterface(Vst::IUnitInfo::iid, &units), St::kResultOk);
    void* unknown = nullptr;
    KEEL_CHECK_EQ(component->queryInterface(Vst::IAttributeList::iid, &unknown), St::kNoInterface);
    KEEL_CHECK(unknown == nullptr);
    St::TUID controllerCid{};
    KEEL_CHECK_EQ(component->getControllerClassId(controllerCid), St::kResultFalse); // the same object is the controller
    KEEL_CHECK(fv::instanceOf(component) != nullptr);
    static_cast<St::FUnknown*>(static_cast<Vst::IUnitInfo*>(units))->release();
    static_cast<St::FUnknown*>(static_cast<Vst::IMidiMapping*>(midi))->release();
    static_cast<St::FUnknown*>(static_cast<Vst::IEditController*>(controller))->release();
    KEEL_CHECK_EQ(component->release(), 0u);
    KEEL_CHECK_EQ(factory->release(), 0u);
}

KEEL_TEST(vst3_buses_and_arrangements_follow_the_spec) {
    Rig rig(fv::definitionFor<GainModel>());
    KEEL_REQUIRE(rig.ok());
    KEEL_CHECK_EQ(rig.component->initialize(&rig.host), St::kResultOk);
    KEEL_CHECK_EQ(rig.component->getBusCount(Vst::kAudio, Vst::kInput), 1);
    KEEL_CHECK_EQ(rig.component->getBusCount(Vst::kAudio, Vst::kOutput), 1);
    KEEL_CHECK_EQ(rig.component->getBusCount(Vst::kEvent, Vst::kInput), 1);
    KEEL_CHECK_EQ(rig.component->getBusCount(Vst::kEvent, Vst::kOutput), 1);
    Vst::BusInfo info{};
    KEEL_REQUIRE_EQ(rig.component->getBusInfo(Vst::kAudio, Vst::kInput, 0, info), St::kResultOk);
    KEEL_CHECK_EQ(ascii(info.name), std::string("in"));
    KEEL_CHECK_EQ(info.channelCount, 2);
    KEEL_CHECK_EQ(info.busType, static_cast<Vst::BusType>(Vst::kMain));
    KEEL_CHECK((info.flags & Vst::BusInfo::kDefaultActive) != 0);
    KEEL_REQUIRE_EQ(rig.component->getBusInfo(Vst::kEvent, Vst::kInput, 0, info), St::kResultOk);
    KEEL_CHECK_EQ(ascii(info.name), std::string("notes"));
    KEEL_CHECK_EQ(info.channelCount, 16);
    KEEL_CHECK(rig.component->getBusInfo(Vst::kAudio, Vst::kInput, 1, info) != St::kResultOk);

    Vst::SpeakerArrangement arr = 0;
    KEEL_REQUIRE_EQ(rig.processor->getBusArrangement(Vst::kOutput, 0, arr), St::kResultOk);
    KEEL_CHECK_EQ(arr, Vst::SpeakerArr::kStereo);
    Vst::SpeakerArrangement mono = Vst::SpeakerArr::kMono;
    KEEL_CHECK_EQ(rig.processor->setBusArrangements(&mono, 1, &mono, 1), St::kResultTrue);
    KEEL_REQUIRE_EQ(rig.processor->getBusArrangement(Vst::kInput, 0, arr), St::kResultOk);
    KEEL_CHECK_EQ(arr, Vst::SpeakerArr::kMono);
    KEEL_REQUIRE_EQ(rig.component->getBusInfo(Vst::kAudio, Vst::kOutput, 0, info), St::kResultOk);
    KEEL_CHECK_EQ(info.channelCount, 1);
    Vst::SpeakerArrangement surround = Vst::SpeakerArr::k51;
    KEEL_CHECK_EQ(rig.processor->setBusArrangements(&surround, 1, &surround, 1), St::kResultFalse); // countered
    KEEL_REQUIRE_EQ(rig.processor->getBusArrangement(Vst::kOutput, 0, arr), St::kResultOk);
    KEEL_CHECK_EQ(arr, Vst::SpeakerArr::kStereo); // the counter-proposal: the bus's default
    KEEL_CHECK_EQ(rig.processor->setBusArrangements(&mono, 2, &mono, 1), St::kResultFalse); // wrong count
    KEEL_CHECK_EQ(rig.processor->canProcessSampleSize(Vst::kSample32), St::kResultTrue);
    KEEL_CHECK_EQ(rig.processor->canProcessSampleSize(Vst::kSample64), St::kResultTrue); // converted at the boundary
    KEEL_CHECK_EQ(rig.processor->getLatencySamples(), 0u);
    KEEL_CHECK_EQ(rig.processor->getTailSamples(), static_cast<St::uint32>(Vst::kNoTail));
    KEEL_CHECK_EQ(rig.component->setActive(1), St::kResultFalse); // no setupProcessing yet
    Vst::ProcessSetup setup{Vst::kRealtime, Vst::kSample32, 128, 44100.0};
    KEEL_CHECK_EQ(rig.processor->setupProcessing(setup), St::kResultOk);
    KEEL_CHECK_EQ(rig.component->setActive(1), St::kResultOk);
    KEEL_CHECK(rig.instance().isActive());
    KEEL_CHECK_EQ(rig.instance().configuration().buses[0].layout.channelCount(), 2u);
    KEEL_CHECK_EQ(rig.processor->setBusArrangements(&mono, 1, &mono, 1), St::kResultFalse); // not while active
    KEEL_CHECK_EQ(rig.component->setActive(0), St::kResultOk);
    KEEL_CHECK_FALSE(rig.instance().isActive());

    Vst::IProcessContextRequirements* requirements = nullptr;
    KEEL_REQUIRE_EQ(rig.object->queryInterface(Vst::IProcessContextRequirements::iid, reinterpret_cast<void**>(&requirements)), St::kResultOk);
    KEEL_CHECK((requirements->getProcessContextRequirements() & Vst::IProcessContextRequirements::kNeedTempo) != 0);
    requirements->release();
}

KEEL_TEST(vst3_parameters_expose_the_table_and_midi_controllers) {
    Rig rig(fv::definitionFor<GainModel>());
    KEEL_REQUIRE(rig.ok());
    const params::Table& table = rig.instance().parameters();
    KEEL_CHECK_EQ(rig.controller->getParameterCount(), static_cast<St::int32>(table.size() + 16 * 130));
    Vst::ParameterInfo info{};
    KEEL_REQUIRE_EQ(rig.controller->getParameterInfo(0, info), St::kResultOk);
    KEEL_CHECK_EQ(ascii(info.title), std::string("Gain"));
    KEEL_CHECK(info.id < 0x7F000000u);
    KEEL_CHECK((info.flags & Vst::ParameterInfo::kCanAutomate) != 0);
    KEEL_CHECK_EQ(info.stepCount, 0);
    KEEL_CHECK_NEAR(info.defaultNormalizedValue, 0.5, 1e-9); // gain 1.0 over 0..2
    const Vst::ParamID gainId = info.id;
    KEEL_REQUIRE_EQ(rig.controller->getParameterInfo(1, info), St::kResultOk);
    KEEL_CHECK_EQ(ascii(info.title), std::string("Mute"));
    KEEL_CHECK_EQ(info.stepCount, 1);
    const std::uint32_t bypassIndex = rig.instance().bypassParameter();
    KEEL_REQUIRE_EQ(rig.controller->getParameterInfo(static_cast<St::int32>(bypassIndex), info), St::kResultOk);
    KEEL_CHECK((info.flags & Vst::ParameterInfo::kIsBypass) != 0);
    KEEL_CHECK((info.flags & Vst::ParameterInfo::kIsHidden) != 0);

    // Values and text through the mapping (gain is linear 0..2).
    KEEL_CHECK_NEAR(rig.controller->getParamNormalized(gainId), 0.5, 1e-9);
    KEEL_CHECK_EQ(rig.controller->setParamNormalized(gainId, 0.25), St::kResultOk);
    KEEL_CHECK_NEAR(rig.controller->getParamNormalized(gainId), 0.25, 1e-6);
    KEEL_CHECK_NEAR(rig.instance().values().get(0), 0.5f, 1e-6f);
    KEEL_CHECK_NEAR(rig.controller->normalizedParamToPlain(gainId, 0.75), 1.5, 1e-6);
    KEEL_CHECK_NEAR(rig.controller->plainParamToNormalized(gainId, 1.5), 0.75, 1e-6);
    Vst::String128 text{};
    KEEL_REQUIRE_EQ(rig.controller->getParamStringByValue(gainId, 0.75, text), St::kResultOk);
    KEEL_CHECK(ascii(text).find("1.5") != std::string::npos);
    Vst::ParamValue parsed = 0.0;
    setString(text, "0.5");
    KEEL_REQUIRE_EQ(rig.controller->getParamValueByString(gainId, text, parsed), St::kResultOk);
    KEEL_CHECK_NEAR(parsed, 0.25, 1e-6);
    setString(text, "not a number");
    KEEL_CHECK(rig.controller->getParamValueByString(gainId, text, parsed) != St::kResultOk);
    KEEL_CHECK(rig.controller->setParamNormalized(0x12345678u, 0.5) != St::kResultOk);

    // Hidden MIDI controller parameters and their mapping.
    const auto midiIndex = static_cast<St::int32>(table.size() + 1 * 130 + Vst::kCtrlModWheel); // channel 2, mod wheel
    KEEL_REQUIRE_EQ(rig.controller->getParameterInfo(midiIndex, info), St::kResultOk);
    KEEL_CHECK((info.flags & Vst::ParameterInfo::kIsHidden) != 0);
    KEEL_CHECK((info.flags & Vst::ParameterInfo::kCanAutomate) == 0);
    KEEL_CHECK(ascii(info.title).find("CC 1") != std::string::npos);
    Vst::IMidiMapping* mapping = nullptr;
    KEEL_REQUIRE_EQ(rig.object->queryInterface(Vst::IMidiMapping::iid, reinterpret_cast<void**>(&mapping)), St::kResultOk);
    Vst::ParamID mapped = 0;
    KEEL_CHECK_EQ(mapping->getMidiControllerAssignment(0, 1, Vst::kCtrlModWheel, mapped), St::kResultTrue);
    KEEL_CHECK_EQ(mapped, info.id);
    KEEL_CHECK_EQ(mapping->getMidiControllerAssignment(0, 16, Vst::kCtrlModWheel, mapped), St::kResultFalse);
    KEEL_CHECK_EQ(mapping->getMidiControllerAssignment(1, 0, Vst::kCtrlModWheel, mapped), St::kResultFalse);
    KEEL_CHECK_EQ(mapping->getMidiControllerAssignment(0, 0, Vst::kCtrlPolyPressure, mapped), St::kResultFalse);
    mapping->release();
    KEEL_CHECK_EQ(rig.controller->setParamNormalized(info.id, 0.6), St::kResultOk);
    KEEL_CHECK_NEAR(rig.controller->getParamNormalized(info.id), 0.6, 1e-9);
    Vst::ParamID bendId = 0;
    KEEL_REQUIRE_EQ(rig.object->queryInterface(Vst::IMidiMapping::iid, reinterpret_cast<void**>(&mapping)), St::kResultOk);
    KEEL_CHECK_EQ(mapping->getMidiControllerAssignment(0, 0, Vst::kPitchBend, bendId), St::kResultTrue);
    mapping->release();
    KEEL_CHECK_NEAR(rig.controller->getParamNormalized(bendId), 0.5, 1e-9); // centred by default

    // Units: one root, no programs.
    Vst::IUnitInfo* units = nullptr;
    KEEL_REQUIRE_EQ(rig.object->queryInterface(Vst::IUnitInfo::iid, reinterpret_cast<void**>(&units)), St::kResultOk);
    KEEL_CHECK_EQ(units->getUnitCount(), 1);
    Vst::UnitInfo unit{};
    KEEL_CHECK_EQ(units->getUnitInfo(0, unit), St::kResultOk);
    KEEL_CHECK_EQ(unit.id, Vst::kRootUnitId);
    KEEL_CHECK_EQ(units->getProgramListCount(), 0);
    units->release();
}

KEEL_TEST(vst3_processing_carries_audio_parameters_events_and_transport) {
    Rig rig(fv::definitionFor<ProbeModel>());
    KEEL_REQUIRE(rig.ok());
    KEEL_REQUIRE(rig.start(48000.0, Block::kFrames));
    const ProbeModel* probe = rig.instance().modelAs<ProbeModel>();
    KEEL_REQUIRE(probe != nullptr);
    const Vst::ParamID levelId = rig.paramId(0);
    Vst::IMidiMapping* mapping = nullptr;
    KEEL_REQUIRE_EQ(rig.object->queryInterface(Vst::IMidiMapping::iid, reinterpret_cast<void**>(&mapping)), St::kResultOk);
    Vst::ParamID modWheel = 0;
    Vst::ParamID bend = 0;
    Vst::ParamID aftertouch = 0;
    KEEL_CHECK_EQ(mapping->getMidiControllerAssignment(0, 0, Vst::kCtrlModWheel, modWheel), St::kResultTrue);
    KEEL_CHECK_EQ(mapping->getMidiControllerAssignment(0, 0, Vst::kPitchBend, bend), St::kResultTrue);
    KEEL_CHECK_EQ(mapping->getMidiControllerAssignment(0, 0, Vst::kAfterTouch, aftertouch), St::kResultTrue);
    mapping->release();

    // Block 1: a level change at frame 0, a note on with a pitch bend and a controller.
    {
        Block block(false);
        block.params.add(levelId, 0, 1.0); // plain 1.0
        Vst::Event on{};
        on.busIndex = 0;
        on.sampleOffset = 3;
        on.type = Vst::Event::kNoteOnEvent;
        on.noteOn.channel = 0;
        on.noteOn.pitch = 60;
        on.noteOn.velocity = 0.8f;
        on.noteOn.noteId = 7;
        on.noteOn.tuning = 50.0f; // cents
        block.events.events.push_back(on);
        block.params.add(modWheel, 10, 0.5);
        block.params.add(bend, 20, 1.0); // +2 semitones for the note on channel 0
        block.params.add(aftertouch, 30, 0.25);
        Vst::Event pressure{};
        pressure.busIndex = 0;
        pressure.sampleOffset = 40;
        pressure.type = Vst::Event::kPolyPressureEvent;
        pressure.polyPressure.channel = 0;
        pressure.polyPressure.pitch = 60;
        pressure.polyPressure.pressure = 0.9f;
        pressure.polyPressure.noteId = 7;
        block.events.events.push_back(pressure);
        Vst::Event tuning{};
        tuning.busIndex = 0;
        tuning.sampleOffset = 50;
        tuning.type = Vst::Event::kNoteExpressionValueEvent;
        tuning.noteExpressionValue.typeId = Vst::kTuningTypeID;
        tuning.noteExpressionValue.noteId = 7;
        tuning.noteExpressionValue.value = 0.75; // +60 semitones
        block.events.events.push_back(tuning);
        block.context.state = Vst::ProcessContext::kTempoValid | Vst::ProcessContext::kTimeSigValid | Vst::ProcessContext::kPlaying |
                              Vst::ProcessContext::kProjectTimeMusicValid | Vst::ProcessContext::kContTimeValid;
        block.context.sampleRate = 48000.0;
        block.context.projectTimeSamples = 96000;
        block.context.continousTimeSamples = 4096;
        block.context.projectTimeMusic = 8.0;
        block.context.tempo = 100.0;
        block.context.timeSigNumerator = 3;
        block.context.timeSigDenominator = 4;
        block.data.processContext = &block.context;
        KEEL_REQUIRE_EQ(rig.processor->process(block.data), St::kResultOk);
        KEEL_CHECK_EQ(probe->blocks, std::uint64_t{1});
        KEEL_CHECK_NEAR(probe->lastLevel, 1.0f, 1e-6f);
        KEEL_CHECK_NEAR(block.out[0][10], 1.0f, 1e-6f);
        KEEL_CHECK_EQ(block.out[1][10], 0.0f);
        KEEL_CHECK_EQ(block.outBus.silenceFlags, std::uint64_t{2}); // channel 1 constant zero
        KEEL_CHECK_NEAR(probe->lastBpm, 100.0, 1e-9);
        KEEL_CHECK(probe->lastPlaying);
        KEEL_CHECK_NEAR(probe->lastPpq, 8.0, 1e-9);
        KEEL_CHECK_EQ(probe->lastSamplePosition, base::SamplePosition{96000});
        KEEL_CHECK_EQ(probe->lastPosition, base::SamplePosition{4096});
        KEEL_CHECK((probe->lastFlags & processor::FlagSteadyTime) != 0);
        // Events in order: note on (3), CC raw (10), bend raw + tuning expression (20), aftertouch raw + pressure (30),
        // poly pressure (40), tuning expression (50).
        KEEL_REQUIRE_EQ(probe->eventCount, 8u);
        KEEL_CHECK(probe->kinds[0] == events::EventKind::NoteOn);
        KEEL_CHECK_EQ(probe->frames[0], 3u);
        KEEL_CHECK_NEAR(probe->values[0], 7.0, 1e-9); // the host's note id
        KEEL_CHECK(probe->kinds[1] == events::EventKind::Midi1);
        KEEL_CHECK_NEAR(probe->values[1], 0xB0 * 65536.0 + 1 * 256.0 + 64, 1e-9);
        KEEL_CHECK_EQ(probe->frames[1], 10u);
        KEEL_CHECK(probe->kinds[2] == events::EventKind::Midi1); // pitch bend raw
        KEEL_CHECK(probe->kinds[3] == events::EventKind::NoteExpression);
        KEEL_CHECK(probe->expressionKinds[3] == events::ExpressionKind::Tuning);
        KEEL_CHECK_NEAR(probe->values[3], 2.0, 1e-9);
        KEEL_CHECK_EQ(probe->frames[3], 20u);
        KEEL_CHECK(probe->kinds[4] == events::EventKind::Midi1); // aftertouch raw
        KEEL_CHECK(probe->kinds[5] == events::EventKind::NoteExpression);
        KEEL_CHECK(probe->expressionKinds[5] == events::ExpressionKind::Pressure);
        KEEL_CHECK_NEAR(probe->values[5], 0.25, 1e-9);
        KEEL_CHECK(probe->kinds[6] == events::EventKind::NoteExpression);
        KEEL_CHECK(probe->expressionKinds[6] == events::ExpressionKind::Pressure);
        KEEL_CHECK_NEAR(probe->values[6], 0.9, 1e-6);
        KEEL_CHECK(probe->kinds[7] == events::EventKind::NoteExpression);
        KEEL_CHECK(probe->expressionKinds[7] == events::ExpressionKind::Tuning);
        KEEL_CHECK_NEAR(probe->values[7], 60.0, 1e-9);
        // The model's answers: a note on, a controller message and a tuning expression.
        KEEL_REQUIRE_EQ(block.outEvents.events.size(), std::size_t{3});
        KEEL_CHECK_EQ(block.outEvents.events[0].type, static_cast<St::uint16>(Vst::Event::kNoteOnEvent));
        KEEL_CHECK_EQ(block.outEvents.events[0].noteOn.pitch, static_cast<St::int16>(72));
        KEEL_CHECK_EQ(block.outEvents.events[0].sampleOffset, 3);
        KEEL_CHECK_EQ(block.outEvents.events[1].type, static_cast<St::uint16>(Vst::Event::kLegacyMIDICCOutEvent));
        KEEL_CHECK_EQ(block.outEvents.events[1].midiCCOut.controlNumber, static_cast<St::uint8>(74));
        KEEL_CHECK_EQ(block.outEvents.events[1].midiCCOut.value, static_cast<St::int8>(100));
        KEEL_CHECK_EQ(block.outEvents.events[2].type, static_cast<St::uint16>(Vst::Event::kNoteExpressionValueEvent));
        KEEL_CHECK_EQ(block.outEvents.events[2].noteExpressionValue.typeId, static_cast<Vst::NoteExpressionTypeID>(Vst::kTuningTypeID));
        KEEL_CHECK_NEAR(block.outEvents.events[2].noteExpressionValue.value, 0.55, 1e-9); // +12 semitones
    }
    // Block 2: the note goes off; a bend afterwards addresses no note.
    {
        Block block(false);
        Vst::Event off{};
        off.busIndex = 0;
        off.sampleOffset = 0;
        off.type = Vst::Event::kNoteOffEvent;
        off.noteOff.channel = 0;
        off.noteOff.pitch = 60;
        off.noteOff.velocity = 0.5f;
        off.noteOff.noteId = 7;
        block.events.events.push_back(off);
        block.params.add(bend, 5, 0.0);
        KEEL_REQUIRE_EQ(rig.processor->process(block.data), St::kResultOk);
        KEEL_REQUIRE_EQ(probe->eventCount, 2u);
        KEEL_CHECK(probe->kinds[0] == events::EventKind::NoteOff);
        KEEL_CHECK(probe->kinds[1] == events::EventKind::Midi1); // the raw bend only
        KEEL_CHECK_EQ(probe->lastPosition, base::SamplePosition{4096 + Block::kFrames}); // our own count without context
    }
    // A flush call (no audio) applies parameters at once and runs the model's flush.
    {
        Block block(false);
        block.data.numSamples = 0;
        block.params.add(levelId, 0, 0.25);
        KEEL_REQUIRE_EQ(rig.processor->process(block.data), St::kResultOk);
        KEEL_CHECK_EQ(probe->flushes, 1u);
        KEEL_CHECK_NEAR(rig.instance().values().get(0), 0.25f, 1e-6f);
        KEEL_CHECK_NEAR(rig.controller->getParamNormalized(levelId), 0.25, 1e-6);
    }
    // Realtime safety of process under the guard.
    {
        Block block(false);
        block.params.add(levelId, 0, 0.5);
        KEEL_CHECK_REALTIME_SAFE("vst3 process", [&]() noexcept { static_cast<void>(rig.processor->process(block.data)); });
    }
    KEEL_CHECK_EQ(rig.processor->setProcessing(0), St::kResultOk);
    KEEL_CHECK_EQ(rig.component->setActive(0), St::kResultOk);
}

// A host can have a time line and no tempo map: VST3 always gives the sample position, and gives quarter
// notes and the bar start only under their own flags. Without `hasMusicalPosition` a ppq of 0 cannot be
// told from the downbeat at the start of a song. Asked by Velocity Magnet 2026-09-27 (their K-2).
KEEL_TEST(vst3_transport_says_whether_the_quarter_notes_and_the_bar_start_are_meaningful) {
    Rig rig(fv::definitionFor<ProbeModel>());
    KEEL_REQUIRE(rig.ok());
    KEEL_REQUIRE(rig.start(48000.0, Block::kFrames));
    const ProbeModel* probe = rig.instance().modelAs<ProbeModel>();
    KEEL_REQUIRE(probe != nullptr);

    // A time line and nothing musical: position yes, quarter notes and bar start no.
    {
        Block block(false);
        block.context.state = Vst::ProcessContext::kTempoValid | Vst::ProcessContext::kPlaying;
        block.context.sampleRate = 48000.0;
        block.context.projectTimeSamples = 48000;
        block.context.tempo = 120.0;
        block.data.processContext = &block.context;
        KEEL_REQUIRE_EQ(rig.processor->process(block.data), St::kResultOk);
        KEEL_CHECK(probe->lastHasPosition);
        KEEL_CHECK_FALSE(probe->lastHasMusicalPosition);
        KEEL_CHECK_FALSE(probe->lastHasBarPosition);
        KEEL_CHECK_EQ(probe->lastPpq, 0.0);
        KEEL_CHECK_EQ(probe->lastSamplePosition, base::SamplePosition{48000});
    }
    // Quarter notes without a bar start: VST3 states the two separately, and so does the transport.
    {
        Block block(false);
        block.context.state = Vst::ProcessContext::kTempoValid | Vst::ProcessContext::kPlaying |
                              Vst::ProcessContext::kProjectTimeMusicValid;
        block.context.sampleRate = 48000.0;
        block.context.projectTimeSamples = 96000;
        block.context.projectTimeMusic = 4.0;
        block.context.tempo = 120.0;
        block.data.processContext = &block.context;
        KEEL_REQUIRE_EQ(rig.processor->process(block.data), St::kResultOk);
        KEEL_CHECK(probe->lastHasMusicalPosition);
        KEEL_CHECK_FALSE(probe->lastHasBarPosition);
        KEEL_CHECK_EQ(probe->lastPpq, 4.0);
    }
    // Both, and the values arrive as the host gave them.
    {
        Block block(false);
        block.context.state = Vst::ProcessContext::kTempoValid | Vst::ProcessContext::kPlaying |
                              Vst::ProcessContext::kProjectTimeMusicValid | Vst::ProcessContext::kBarPositionValid;
        block.context.sampleRate = 48000.0;
        block.context.projectTimeSamples = 144000;
        block.context.projectTimeMusic = 6.0;
        block.context.barPositionMusic = 4.0;
        block.context.tempo = 120.0;
        block.data.processContext = &block.context;
        KEEL_REQUIRE_EQ(rig.processor->process(block.data), St::kResultOk);
        KEEL_CHECK(probe->lastHasPosition);
        KEEL_CHECK(probe->lastHasMusicalPosition);
        KEEL_CHECK(probe->lastHasBarPosition);
        KEEL_CHECK_EQ(probe->lastPpq, 6.0);
        KEEL_CHECK_EQ(probe->lastBarStartPpq, 4.0);
    }
}

// A note starts under the bend and pressure its channel holds (keel/events/mpe.hpp). Until 2026-09-27 the
// adapter kept that rule only for a bend that arrived after the note: one held from an earlier block, or set
// earlier in the same block, reached no note that started under it. Asked by Velocity Magnet (their K-4),
// found by reading and not run until this test.
KEEL_TEST(vst3_a_note_that_starts_under_a_held_bend_and_pressure_starts_with_them) {
    Rig rig(fv::definitionFor<ProbeModel>());
    KEEL_REQUIRE(rig.ok());
    KEEL_REQUIRE(rig.start(48000.0, Block::kFrames));
    const ProbeModel* probe = rig.instance().modelAs<ProbeModel>();
    KEEL_REQUIRE(probe != nullptr);
    Vst::IMidiMapping* mapping = nullptr;
    KEEL_REQUIRE_EQ(rig.object->queryInterface(Vst::IMidiMapping::iid, reinterpret_cast<void**>(&mapping)), St::kResultOk);
    Vst::ParamID bend = 0;
    Vst::ParamID aftertouch = 0;
    KEEL_REQUIRE_EQ(mapping->getMidiControllerAssignment(0, 0, Vst::kPitchBend, bend), St::kResultTrue);
    KEEL_REQUIRE_EQ(mapping->getMidiControllerAssignment(0, 0, Vst::kAfterTouch, aftertouch), St::kResultTrue);
    mapping->release();

    auto noteOn = [](St::int32 offset, St::int16 pitch, St::int32 noteId) {
        Vst::Event on{};
        on.busIndex = 0;
        on.sampleOffset = offset;
        on.type = Vst::Event::kNoteOnEvent;
        on.noteOn.channel = 0;
        on.noteOn.pitch = pitch;
        on.noteOn.velocity = 0.8f;
        on.noteOn.noteId = noteId;
        return on;
    };
    // The expressions the model received, in order, as (frame, kind, value).
    struct Seen {
        std::uint32_t frame;
        events::ExpressionKind kind;
        double value;
    };
    auto expressions = [&]() {
        std::vector<Seen> seen;
        for (std::uint32_t i = 0; i < probe->eventCount && i < 32; ++i) {
            if (probe->kinds[i] == events::EventKind::NoteExpression) {
                seen.push_back(Seen{static_cast<std::uint32_t>(probe->frames[i]), probe->expressionKinds[i], probe->values[i]});
            }
        }
        return seen;
    };

    // Block 1: a bend of +1 semitone (0.75 at the default range of 2) and pressure 0.6 are held, no note.
    {
        Block block(false);
        block.params.add(bend, 0, 0.75);
        block.params.add(aftertouch, 0, 0.6);
        KEEL_REQUIRE_EQ(rig.processor->process(block.data), St::kResultOk);
        KEEL_CHECK(expressions().empty()); // no note to express on yet
    }
    // Block 2: a note starts at frame 10 under both.
    {
        Block block(false);
        block.events.events.push_back(noteOn(10, 60, 7));
        KEEL_REQUIRE_EQ(rig.processor->process(block.data), St::kResultOk);
        const std::vector<Seen> seen = expressions();
        for (const Seen& s : seen) {
            std::printf("    block 2: frame %u kind %d value %.4f\n", s.frame, static_cast<int>(s.kind), s.value);
        }
        KEEL_REQUIRE_EQ(seen.size(), std::size_t{2});
        KEEL_CHECK_EQ(seen[0].frame, 10u);
        KEEL_CHECK(seen[0].kind == events::ExpressionKind::Tuning);
        KEEL_CHECK_NEAR(seen[0].value, 1.0, 1e-9);
        KEEL_CHECK_EQ(seen[1].frame, 10u);
        KEEL_CHECK(seen[1].kind == events::ExpressionKind::Pressure);
        KEEL_CHECK_NEAR(seen[1].value, 0.6, 1e-9);
    }
    // Block 3: the bend moves to -1 semitone at frame 5 and a second note starts at frame 20. The sounding note
    // hears the move at 5; the new one starts at 20 under -1, which must be the last tuning it is given there.
    {
        Block block(false);
        block.events.events.push_back(noteOn(20, 64, 8));
        block.params.add(bend, 5, 0.25);
        KEEL_REQUIRE_EQ(rig.processor->process(block.data), St::kResultOk);
        const std::vector<Seen> seen = expressions();
        double lastTuningAt20 = 0.0;
        bool tunedAt20 = false;
        bool tunedAt5 = false;
        for (const Seen& s : seen) {
            std::printf("    block 3: frame %u kind %d value %.4f\n", s.frame, static_cast<int>(s.kind), s.value);
            if (s.kind == events::ExpressionKind::Tuning && s.frame == 20u) {
                lastTuningAt20 = s.value;
                tunedAt20 = true;
            }
            if (s.kind == events::ExpressionKind::Tuning && s.frame == 5u) {
                tunedAt5 = true;
                KEEL_CHECK_NEAR(s.value, -1.0, 1e-9);
            }
        }
        KEEL_CHECK(tunedAt5);
        KEEL_CHECK(tunedAt20);
        KEEL_CHECK_NEAR(lastTuningAt20, -1.0, 1e-9);
    }
    // Block 4: the bend back at the centre and pressure released: a note starting now carries neither, as a
    // note under no bend always did.
    {
        Block block(false);
        block.params.add(bend, 0, 0.5);
        block.params.add(aftertouch, 0, 0.0);
        KEEL_REQUIRE_EQ(rig.processor->process(block.data), St::kResultOk);
    }
    {
        Block block(false);
        block.events.events.push_back(noteOn(3, 67, 9));
        KEEL_REQUIRE_EQ(rig.processor->process(block.data), St::kResultOk);
        KEEL_CHECK(expressions().empty());
    }
}

namespace {

/// What one block of the bend-and-pressure test delivered to a probe: raw messages and expressions, by frame.
struct VoiceSeen {
    std::uint32_t rawBends = 0;
    std::uint32_t rawPressures = 0;
    std::vector<std::pair<std::uint32_t, double>> tunings;   ///< (frame, semitones)
    std::vector<std::pair<std::uint32_t, double>> pressures; ///< (frame, value)
};

/// Holds a bend of 0.75 and pressure 0.6 in one block, then plays a note under them at frame 10, moves the
/// bend to 0.25 at 20 and the pressure to 0.3 at 25, and sends the host's own tuning for the note (+60
/// semitones) at 30 and its poly pressure (0.9) at 40. Returns what the second block delivered; `ok` is false
/// when the plug-in could not be driven.
template <class Probe>
VoiceSeen playUnderABend(bool& ok) {
    VoiceSeen seen;
    ok = false;
    Rig rig(fv::definitionFor<Probe>());
    if (!rig.ok() || !rig.start(48000.0, Block::kFrames)) {
        return seen;
    }
    const Probe* probe = rig.instance().template modelAs<Probe>();
    Vst::IMidiMapping* mapping = nullptr;
    if (probe == nullptr || rig.object->queryInterface(Vst::IMidiMapping::iid, reinterpret_cast<void**>(&mapping)) != St::kResultOk) {
        return seen;
    }
    Vst::ParamID bend = 0;
    Vst::ParamID aftertouch = 0;
    const bool mapped = mapping->getMidiControllerAssignment(0, 0, Vst::kPitchBend, bend) == St::kResultTrue &&
                        mapping->getMidiControllerAssignment(0, 0, Vst::kAfterTouch, aftertouch) == St::kResultTrue;
    mapping->release();
    if (!mapped) {
        return seen;
    }
    {
        Block block(false);
        block.params.add(bend, 0, 0.75);
        block.params.add(aftertouch, 0, 0.6);
        if (rig.processor->process(block.data) != St::kResultOk) {
            return seen;
        }
    }
    Block block(false);
    Vst::Event on{};
    on.busIndex = 0;
    on.sampleOffset = 10;
    on.type = Vst::Event::kNoteOnEvent;
    on.noteOn.channel = 0;
    on.noteOn.pitch = 60;
    on.noteOn.velocity = 0.8f;
    on.noteOn.noteId = 7;
    block.events.events.push_back(on);
    block.params.add(bend, 20, 0.25);
    block.params.add(aftertouch, 25, 0.3);
    Vst::Event tuning{};
    tuning.busIndex = 0;
    tuning.sampleOffset = 30;
    tuning.type = Vst::Event::kNoteExpressionValueEvent;
    tuning.noteExpressionValue.typeId = Vst::kTuningTypeID;
    tuning.noteExpressionValue.noteId = 7;
    tuning.noteExpressionValue.value = 0.75; // +60 semitones
    block.events.events.push_back(tuning);
    Vst::Event pressure{};
    pressure.busIndex = 0;
    pressure.sampleOffset = 40;
    pressure.type = Vst::Event::kPolyPressureEvent;
    pressure.polyPressure.channel = 0;
    pressure.polyPressure.pitch = 60;
    pressure.polyPressure.pressure = 0.9f;
    pressure.polyPressure.noteId = 7;
    block.events.events.push_back(pressure);
    if (rig.processor->process(block.data) != St::kResultOk) {
        return seen;
    }
    for (std::uint32_t i = 0; i < probe->eventCount && i < 32; ++i) {
        const auto frame = static_cast<std::uint32_t>(probe->frames[i]);
        if (probe->kinds[i] == events::EventKind::Midi1) {
            const auto status = static_cast<std::uint32_t>(probe->values[i]) >> 16;
            seen.rawBends += status == 0xE0u ? 1u : 0u;
            seen.rawPressures += status == 0xD0u ? 1u : 0u;
        } else if (probe->kinds[i] == events::EventKind::NoteExpression) {
            if (probe->expressionKinds[i] == events::ExpressionKind::Tuning) {
                seen.tunings.emplace_back(frame, probe->values[i]);
            } else if (probe->expressionKinds[i] == events::ExpressionKind::Pressure) {
                seen.pressures.emplace_back(frame, probe->values[i]);
            }
        }
    }
    ok = true;
    return seen;
}

} // namespace

// ADR-0055. A port that takes a channel's bend and pressure raw gets the raw messages and nothing made from them,
// at a change and at a note's start alike, while the host's own per-note expression still arrives: one form, so a
// product that applies its own bend range cannot bend twice. Asked by Codex for Glass Armonica, whose range lost to
// the two-semitone copy (2026-10-03); EARTHQUAKE, which follows both copies, bends by its range plus two semitones in
// a VST3 host (by reading). A port that keeps the copy may declare the range it is made at.
KEEL_TEST(vst3_a_port_takes_a_channels_bend_and_pressure_raw_or_at_its_declared_range) {
    bool ok = false;
    const VoiceSeen raw = playUnderABend<RawVoiceProbeModel>(ok);
    KEEL_REQUIRE(ok);
    KEEL_CHECK_EQ(raw.rawBends, 1u);     // the move at 20; the held bend came raw in the first block
    KEEL_CHECK_EQ(raw.rawPressures, 1u); // the move at 25, likewise
    KEEL_REQUIRE_EQ(raw.tunings.size(), std::size_t{1}); // the host's own, and nothing made from the bend
    KEEL_CHECK_EQ(raw.tunings[0].first, 30u);
    KEEL_CHECK_NEAR(raw.tunings[0].second, 60.0, 1e-9);
    KEEL_REQUIRE_EQ(raw.pressures.size(), std::size_t{1}); // the host's poly pressure, and nothing made from the channel's
    KEEL_CHECK_EQ(raw.pressures[0].first, 40u);
    KEEL_CHECK_NEAR(raw.pressures[0].second, 0.9, 1e-6);

    // Kept, the copy follows the declared twelve semitones: +6 under the held 0.75 when the note starts, -6 at the
    // move, and the host's own tuning after them, unscaled.
    const VoiceSeen wide = playUnderABend<WideBendProbeModel>(ok);
    KEEL_REQUIRE(ok);
    KEEL_CHECK_EQ(wide.rawBends, 1u);
    KEEL_REQUIRE_EQ(wide.tunings.size(), std::size_t{3});
    KEEL_CHECK_EQ(wide.tunings[0].first, 10u);
    KEEL_CHECK_NEAR(wide.tunings[0].second, 6.0, 1e-9);
    KEEL_CHECK_EQ(wide.tunings[1].first, 20u);
    KEEL_CHECK_NEAR(wide.tunings[1].second, -6.0, 1e-9);
    KEEL_CHECK_NEAR(wide.tunings[2].second, 60.0, 1e-9);
    KEEL_CHECK_EQ(wide.rawPressures, 1u); // the raw copy too
    // The channel's 0.6 at the note's start, its 0.3 at the move, and the host's own 0.9.
    KEEL_REQUIRE_EQ(wide.pressures.size(), std::size_t{3});
    KEEL_CHECK_EQ(wide.pressures[0].first, 10u);
    KEEL_CHECK_NEAR(wide.pressures[0].second, 0.6, 1e-6);
    KEEL_CHECK_EQ(wide.pressures[1].first, 25u);
    KEEL_CHECK_NEAR(wide.pressures[1].second, 0.3, 1e-6);
    KEEL_CHECK_NEAR(wide.pressures[2].second, 0.9, 1e-6);

    // The probe as it always was, with the default range: the copy at two semitones, as before ADR-0055.
    const VoiceSeen before = playUnderABend<ProbeModel>(ok);
    KEEL_REQUIRE(ok);
    KEEL_REQUIRE_EQ(before.tunings.size(), std::size_t{3});
    KEEL_CHECK_NEAR(before.tunings[0].second, 1.0, 1e-9);
    KEEL_CHECK_NEAR(before.tunings[1].second, -1.0, 1e-9);
}

KEEL_TEST(vst3_input_buses_and_silence_flags_reach_the_model) {
    Rig rig(fv::definitionFor<GainModel>());
    KEEL_REQUIRE(rig.ok());
    KEEL_REQUIRE(rig.start(48000.0, Block::kFrames));
    Block block(true);
    block.inBus.silenceFlags = 0; // live input
    block.params.add(rig.paramId(0), 0, 0.25); // gain 0.5
    KEEL_REQUIRE_EQ(rig.processor->process(block.data), St::kResultOk);
    for (St::int32 f = 0; f < Block::kFrames; ++f) {
        KEEL_CHECK_NEAR(block.out[0][f], block.in[0][f] * 0.5f, 1e-6f);
        KEEL_CHECK_NEAR(block.out[1][f], block.in[1][f] * 0.5f, 1e-6f);
    }
    KEEL_CHECK_EQ(block.outBus.silenceFlags, std::uint64_t{0});
    // Without an input bus in the call the model reads silence at the bus's width and produces silence.
    Block silent(false);
    KEEL_REQUIRE_EQ(rig.processor->process(silent.data), St::kResultOk);
    KEEL_CHECK_EQ(rig.instance().modelAs<GainModel>()->blocks(), std::uint64_t{2});
}

// A host that processes in place hands the plug-in the same buffer for a channel's input and output.
// Bypass must still play the input as it arrived: until 2026-10-05 the instance read its dry signal
// after the model had written over it, so bypass replayed the effect (COLLISION and Beef Up Down Low,
// 2026-10-04). The adapter's own entry points, driven as such a host drives them; not a run in a DAW.
KEEL_TEST(vst3_a_host_processing_in_place_hears_the_dry_input_when_bypassed) {
    Rig rig(fv::definitionFor<GainModel>());
    KEEL_REQUIRE(rig.ok());
    KEEL_REQUIRE(rig.start(48000.0, Block::kFrames));
    const Vst::ParamID bypass = rig.paramId(static_cast<int>(rig.instance().bypassParameter()));
    // The ramp is 480 frames at 48 kHz, 7.5 blocks of 64: from block 10 every frame is dry.
    std::uint32_t wrong = 0;
    for (int b = 0; b < 12; ++b) {
        Block block(true);
        block.outBus.channelBuffers32 = block.inPointers; // one buffer per channel, both ways
        float arrived[2][Block::kFrames];
        for (int c = 0; c < 2; ++c) {
            for (St::int32 f = 0; f < Block::kFrames; ++f) {
                block.in[c][f] += static_cast<float>(b) * 0.01f; // a different block each time
                arrived[c][f] = block.in[c][f];
            }
        }
        if (b == 0) {
            block.params.add(rig.paramId(0), 0, 0.25); // gain 0.5
        }
        if (b == 1) {
            block.params.add(bypass, 0, 1.0);
        }
        KEEL_REQUIRE_EQ(rig.processor->process(block.data), St::kResultOk);
        for (int c = 0; c < 2; ++c) {
            for (St::int32 f = 0; f < Block::kFrames; ++f) {
                if (b == 0) {
                    wrong += block.in[c][f] == arrived[c][f] * 0.5f ? 0u : 1u; // processed, in place
                } else if (b >= 10) {
                    wrong += block.in[c][f] == arrived[c][f] ? 0u : 1u; // the dry input, exactly
                }
            }
        }
    }
    KEEL_CHECK_EQ(wrong, 0u);
    KEEL_CHECK(rig.instance().bypassed());
}

// RS-11: the model runs with denormals flushed whatever the host's thread had set. The calling
// thread's mode is cleared first, because most hosts - and possibly this test runner - already
// flush, and a model finding flush-to-zero on proves nothing about the adapter unless it was off.
// Asked for on 2026-09-23 by the Bad Memory session, who found the guard documented, the mechanism
// in place and nothing asserting the join between them.
KEEL_TEST(vst3_process_and_flush_run_with_denormals_flushed_whatever_the_host_left) {
    Rig rig(fv::definitionFor<GainModel>());
    KEEL_REQUIRE(rig.ok());
    KEEL_REQUIRE(rig.start(48000.0, Block::kFrames));
    const GainModel* model = rig.instance().modelAs<GainModel>();
    KEEL_REQUIRE(model != nullptr);
    {
        rt::DenormalsPreserved host;
        KEEL_REQUIRE(!rt::DenormalGuard::isFlushEnabled());
        Block block(true);
        KEEL_REQUIRE_EQ(rig.processor->process(block.data), St::kResultOk);
        KEEL_CHECK_FALSE(rt::DenormalGuard::isFlushEnabled()); // the host's mode comes back
        Block flush(true);
        flush.data.numSamples = 0; // a parameter flush without audio
        KEEL_REQUIRE_EQ(rig.processor->process(flush.data), St::kResultOk);
        KEEL_CHECK_FALSE(rt::DenormalGuard::isFlushEnabled());
    }
    KEEL_CHECK_EQ(model->blocks(), std::uint64_t{1});
    KEEL_CHECK_EQ(model->flushingBlocks(), std::uint64_t{1});
    KEEL_CHECK_EQ(model->flushes(), 1u);
    KEEL_CHECK_EQ(model->flushingFlushes(), 1u);
}

// Automation a host delivers only through process() - in an ordinary block, and in a zero-sample call,
// VST3's parameter flush - reaches Control when it polls, with no setParamNormalized on the controller
// to carry it: the instance publishes after both (ADR-0007, amended 2026-10-03). Before that date
// neither did, and a host that did not also call the controller left an open editor showing the old
// value (Chaos Engine, 2026-10-02). The adapter's own entry points, driven as a host drives them; this
// is not a run in a DAW.
KEEL_TEST(vst3_automation_in_a_block_and_in_a_zero_sample_flush_reaches_control) {
    Rig rig(fv::definitionFor<GainModel>());
    KEEL_REQUIRE(rig.ok());
    KEEL_REQUIRE(rig.start(48000.0, Block::kFrames));
    struct Heard final : params::Listener {
        std::vector<std::pair<std::uint32_t, float>> host;
        int other = 0;
        void parameterChanged(std::uint32_t param, float plain, params::EditSource source) override {
            if (source == params::EditSource::Host) {
                host.emplace_back(param, plain);
            } else {
                ++other;
            }
        }
    } heard;
    processor::ControlBridge& bridge = rig.instance().bridge();
    bridge.addListener(&heard);
    const auto poll = [&] {
        base::LockGuard lock(rig.instance().controlMutex()); // as the view's timer holds it
        return bridge.poll();
    };

    Block block(true);
    block.params.add(rig.paramId(0), 0, 0.25); // gain: plain 0.5 of 0..2
    KEEL_REQUIRE_EQ(rig.processor->process(block.data), St::kResultOk);
    const bool afterBlock = poll();
    Block flush(true);
    flush.data.numSamples = 0;
    flush.params.add(rig.paramId(1), 0, 1.0); // mute on
    KEEL_REQUIRE_EQ(rig.processor->process(flush.data), St::kResultOk);
    const bool afterFlush = poll();
    std::printf("    a block then a zero-sample flush: poll() %s then %s; Control heard %zu host value(s), %d of any other source; "
                "%d edit(s) went back to the host\n",
                afterBlock ? "true" : "false", afterFlush ? "true" : "false", heard.host.size(), heard.other,
                rig.handler.performs);
    KEEL_CHECK(afterBlock);
    KEEL_CHECK(afterFlush);
    KEEL_REQUIRE_EQ(heard.host.size(), std::size_t{2});
    KEEL_CHECK_EQ(heard.host[0].first, 0u);
    KEEL_CHECK_NEAR(heard.host[0].second, 0.5f, 1e-6f);
    KEEL_CHECK_EQ(heard.host[1].first, 1u);
    KEEL_CHECK_EQ(heard.host[1].second, 1.0f);
    KEEL_CHECK_EQ(heard.other, 0);
    KEEL_CHECK_EQ(rig.handler.performs, 0); // the host's own values are never reported back to it
    KEEL_CHECK_EQ(bridge.pendingEdits(), 0u);
    KEEL_CHECK_FALSE(bridge.dirty());
    bridge.removeListener(&heard);
}

KEEL_TEST(vst3_processes_64_bit_blocks_by_converting_at_the_boundary) {
    // Keel's engine is single-precision throughout, so a 64-bit block is narrowed on the way in and
    // widened on the way out and is otherwise the same block. That is the claim, and it is testable
    // exactly: the same input through both paths must give bit-identical output.
    Rig wide(fv::definitionFor<GainModel>());
    KEEL_REQUIRE(wide.ok());
    KEEL_CHECK_EQ(wide.processor->canProcessSampleSize(Vst::kSample64), St::kResultTrue);
    KEEL_CHECK_EQ(wide.processor->canProcessSampleSize(Vst::kSample32), St::kResultTrue);
    KEEL_CHECK_EQ(wide.processor->canProcessSampleSize(17), St::kResultFalse);
    KEEL_REQUIRE(wide.start(48000.0, Block::kFrames, Vst::kSample64));

    Rig narrow(fv::definitionFor<GainModel>());
    KEEL_REQUIRE(narrow.ok());
    KEEL_REQUIRE(narrow.start(48000.0, Block::kFrames));

    WideBlock wideBlock(true);
    Block narrowBlock(true);
    // A value no float can hold, so a path that forgot to narrow would show it.
    wideBlock.in[0][0] = 0.1;
    narrowBlock.in[0][0] = 0.1f;
    wideBlock.params.add(wide.paramId(0), 0, 0.25); // gain 0.5
    narrowBlock.params.add(narrow.paramId(0), 0, 0.25);
    KEEL_REQUIRE_EQ(wide.processor->process(wideBlock.data), St::kResultOk);
    KEEL_REQUIRE_EQ(narrow.processor->process(narrowBlock.data), St::kResultOk);
    for (St::int32 f = 0; f < Block::kFrames; ++f) {
        KEEL_CHECK_EQ(wideBlock.out[0][f], static_cast<double>(narrowBlock.out[0][f]));
        KEEL_CHECK_EQ(wideBlock.out[1][f], static_cast<double>(narrowBlock.out[1][f]));
    }
    // And the narrowing is real: 0.1 became a float before the gain touched it. This is the honest
    // limit of the feature - host compatibility, not double-precision arithmetic.
    KEEL_CHECK_EQ(wideBlock.out[0][0], static_cast<double>(0.1f * 0.5f));
    KEEL_CHECK(wideBlock.out[0][0] != 0.05);
    KEEL_CHECK_EQ(wideBlock.outBus.silenceFlags, std::uint64_t{0});

    // A block that is not the width the setup agreed is refused rather than reinterpreted.
    Block wrongWidth(true);
    KEEL_CHECK_EQ(wide.processor->process(wrongWidth.data), St::kInvalidArgument);
    WideBlock alsoWrong(true);
    KEEL_CHECK_EQ(narrow.processor->process(alsoWrong.data), St::kInvalidArgument);

    // Without an input bus in the call the model reads silence, as in the 32-bit path, and the host's
    // stale buffer is still overwritten rather than left alone.
    WideBlock silent(false);
    KEEL_REQUIRE_EQ(wide.processor->process(silent.data), St::kResultOk);
    KEEL_CHECK_EQ(silent.out[0][3], 0.0);
    KEEL_CHECK_EQ(silent.out[1][3], 0.0);
}

KEEL_TEST(vst3_an_input_bus_with_null_sample_pointers_reaches_the_model_as_silence) {
    // VST3 lets a host keep the channel-buffer array and the channel count of an inactive bus while its
    // sample pointers are null (ivstaudioprocessor.h). The adapter neither hands those pointers on as
    // audio (the 32-bit path) nor narrows through them (the 64-bit path), and the instance turns the
    // bus into silence at its configured width (ADR-0049).
    Rig narrow(fv::definitionFor<GainModel>());
    KEEL_REQUIRE(narrow.ok());
    KEEL_REQUIRE(narrow.start(48000.0, Block::kFrames));
    Block block(true);
    block.inPointers[0] = nullptr;
    block.inPointers[1] = nullptr;
    KEEL_REQUIRE_EQ(narrow.processor->process(block.data), St::kResultOk);
    KEEL_CHECK_EQ(narrow.instance().modelAs<GainModel>()->blocks(), std::uint64_t{1});

    Rig wide(fv::definitionFor<GainModel>());
    KEEL_REQUIRE(wide.ok());
    KEEL_REQUIRE(wide.start(48000.0, Block::kFrames, Vst::kSample64));
    WideBlock wideBlock(true);
    wideBlock.inPointers[0] = nullptr;
    wideBlock.inPointers[1] = nullptr;
    KEEL_REQUIRE_EQ(wide.processor->process(wideBlock.data), St::kResultOk);
    KEEL_CHECK_EQ(wide.instance().modelAs<GainModel>()->blocks(), std::uint64_t{1});
    // As with no input bus in the call, the host's stale output is overwritten.
    KEEL_CHECK_EQ(wideBlock.out[0][3], 0.0);
    KEEL_CHECK_EQ(wideBlock.out[1][3], 0.0);
}

KEEL_TEST(vst3_an_output_bus_with_null_sample_pointers_is_absent_and_nothing_is_written_through_it) {
    // The same host habit on the way out: the channel-buffer array and the channel count of an inactive
    // output bus kept, its sample pointers null. The input side has refused that since the test above
    // was written; the output side checked only the array, so the model wrote through null in a 32-bit
    // setup and the copy back to the host's doubles did in a 64-bit one (found by reading, 2026-11-11).
    // A bus with any pointer missing is absent as a whole, so the pointers that are there are left alone.
    for (const int missing : {0, 1, 2}) { // the first channel's pointer, the second's, both
        Rig narrow(fv::definitionFor<GainModel>());
        KEEL_REQUIRE(narrow.ok());
        KEEL_REQUIRE(narrow.start(48000.0, Block::kFrames));
        Block block(true);
        for (St::int32 f = 0; f < Block::kFrames; ++f) {
            block.out[0][f] = 0.75f; // what the host's buffer held before the call
            block.out[1][f] = 0.75f;
        }
        if (missing != 1) {
            block.outPointers[0] = nullptr;
        }
        if (missing != 0) {
            block.outPointers[1] = nullptr;
        }
        KEEL_REQUIRE_EQ(narrow.processor->process(block.data), St::kResultOk);
        KEEL_CHECK_EQ(narrow.instance().modelAs<GainModel>()->blocks(), std::uint64_t{1});
        KEEL_CHECK_EQ(block.out[0][3], 0.75f);
        KEEL_CHECK_EQ(block.out[1][3], 0.75f);

        Rig wide(fv::definitionFor<GainModel>());
        KEEL_REQUIRE(wide.ok());
        KEEL_REQUIRE(wide.start(48000.0, Block::kFrames, Vst::kSample64));
        WideBlock wideBlock(true);
        for (St::int32 f = 0; f < WideBlock::kFrames; ++f) {
            wideBlock.out[0][f] = 0.75;
            wideBlock.out[1][f] = 0.75;
        }
        if (missing != 1) {
            wideBlock.outPointers[0] = nullptr;
        }
        if (missing != 0) {
            wideBlock.outPointers[1] = nullptr;
        }
        KEEL_REQUIRE_EQ(wide.processor->process(wideBlock.data), St::kResultOk);
        KEEL_CHECK_EQ(wide.instance().modelAs<GainModel>()->blocks(), std::uint64_t{1});
        KEEL_CHECK_EQ(wideBlock.out[0][3], 0.75);
        KEEL_CHECK_EQ(wideBlock.out[1][3], 0.75);
    }
    // With its pointers there, the bus is written as it always was.
    Rig whole(fv::definitionFor<GainModel>());
    KEEL_REQUIRE(whole.ok());
    KEEL_REQUIRE(whole.start(48000.0, Block::kFrames));
    Block block(true);
    block.out[0][3] = 0.75f;
    KEEL_REQUIRE_EQ(whole.processor->process(block.data), St::kResultOk);
    KEEL_CHECK(block.out[0][3] != 0.75f);
}

KEEL_TEST(vst3_64_bit_setup_is_refused_when_the_size_is_neither) {
    Rig rig(fv::definitionFor<GainModel>());
    KEEL_REQUIRE(rig.ok());
    KEEL_REQUIRE_EQ(rig.component->initialize(&rig.host), St::kResultOk);
    Vst::ProcessSetup bad{Vst::kRealtime, 17, 64, 48000.0};
    KEEL_CHECK_EQ(rig.processor->setupProcessing(bad), St::kResultFalse);
    Vst::ProcessSetup noRate{Vst::kRealtime, Vst::kSample64, 64, 0.0};
    KEEL_CHECK_EQ(rig.processor->setupProcessing(noRate), St::kResultFalse);
    Vst::ProcessSetup good{Vst::kRealtime, Vst::kSample64, 64, 48000.0};
    KEEL_CHECK_EQ(rig.processor->setupProcessing(good), St::kResultOk);
}

KEEL_TEST(vst3_state_round_trips_with_stream_attributes) {
    Rig rig(fv::definitionFor<ProbeModel>());
    KEEL_REQUIRE(rig.ok());
    KEEL_REQUIRE_EQ(rig.component->initialize(&rig.host), St::kResultOk);
    const Vst::ParamID levelId = rig.paramId(0);
    KEEL_CHECK_EQ(rig.controller->setParamNormalized(levelId, 0.9), St::kResultOk);
    MemoryStream stream;
    stream.shortReads = true;
    KEEL_REQUIRE_EQ(rig.component->getState(&stream), St::kResultOk);
    KEEL_CHECK(!stream.bytes.empty());
    KEEL_CHECK_EQ(rig.controller->setParamNormalized(levelId, 0.1), St::kResultOk);
    stream.position = 0;
    KEEL_REQUIRE_EQ(rig.component->setState(&stream), St::kResultOk);
    KEEL_CHECK_NEAR(rig.controller->getParamNormalized(levelId), 0.9, 1e-6);
    const ProbeModel* probe = rig.instance().modelAs<ProbeModel>();
    KEEL_CHECK(probe->loadedContext == processor::StateContext::Project); // no attributes: the project's
    KEEL_CHECK_EQ(probe->loads, 1u);
    // A preset stream announces itself through its attributes.
    MemoryStream preset;
    preset.withAttributes = true;
    preset.attributes.stateType = Vst::StateType::kDefault;
    KEEL_REQUIRE_EQ(rig.component->getState(&preset), St::kResultOk);
    preset.position = 0;
    KEEL_REQUIRE_EQ(rig.component->setState(&preset), St::kResultOk);
    KEEL_CHECK(probe->loadedContext == processor::StateContext::Preset);
    MemoryStream project;
    project.withAttributes = true;
    project.attributes.stateType = Vst::StateType::kProject;
    KEEL_REQUIRE_EQ(rig.component->getState(&project), St::kResultOk);
    project.position = 0;
    KEEL_REQUIRE_EQ(rig.component->setState(&project), St::kResultOk);
    KEEL_CHECK(probe->loadedContext == processor::StateContext::Project);
    MemoryStream empty;
    KEEL_CHECK(rig.component->setState(&empty) != St::kResultOk);
    KEEL_CHECK_EQ(rig.controller->setComponentState(&stream), St::kResultOk); // the same object already holds it
    // One object, one state: the controller's getState/setState are the component's (a host that
    // saves both stores it twice and loads it twice, which is harmless).
    MemoryStream controllerState;
    KEEL_CHECK_EQ(rig.controller->getState(&controllerState), St::kResultOk);
    KEEL_CHECK_EQ(controllerState.bytes.size(), stream.bytes.size());
    controllerState.position = 0;
    KEEL_CHECK_EQ(rig.controller->setState(&controllerState), St::kResultOk);
}

KEEL_TEST(vst3_edits_and_host_requests_reach_the_handler) {
    Rig rig(fv::definitionFor<GainModel>());
    KEEL_REQUIRE(rig.ok());
    KEEL_REQUIRE_EQ(rig.component->initialize(&rig.host), St::kResultOk);
    KEEL_CHECK_EQ(rig.controller->setComponentHandler(&rig.handler), St::kResultOk);
    const Vst::ParamID gainId = rig.paramId(0);
    processor::ControlBridge& bridge = rig.instance().bridge();
    bridge.beginGesture(0);
    bridge.set(0, 1.5f);
    bridge.endGesture(0);
    KEEL_CHECK_EQ(rig.handler.performs, 0);
    fv::pumpMainThread(rig.object);
    KEEL_CHECK_EQ(rig.handler.begins, 1);
    KEEL_CHECK_EQ(rig.handler.performs, 1);
    KEEL_CHECK_EQ(rig.handler.ends, 1);
    KEEL_CHECK_EQ(rig.handler.lastId, gainId);
    KEEL_CHECK_NEAR(rig.handler.lastValue, 0.75, 1e-6);
    KEEL_CHECK(rig.handler.dirtyCalls >= 1); // the edit marked the state dirty
    KEEL_CHECK(rig.handler.dirty);
    processor::HostLink& link = rig.instance().host();
    link.latencyChanged(64);
    KEEL_CHECK_EQ(rig.handler.restarts, 1);
    KEEL_CHECK((rig.handler.lastRestartFlags & Vst::kLatencyChanged) != 0);
    link.requestParameterRescan(0);
    KEEL_CHECK_EQ(rig.handler.restarts, 2);
    KEEL_CHECK((rig.handler.lastRestartFlags & Vst::kParamValuesChanged) != 0);
    fv::pumpMainThread(nullptr); // harmless
    KEEL_CHECK_EQ(rig.controller->setComponentHandler(nullptr), St::kResultOk);
}

// The host's echoes of the plug-in's own edits (the 2026-09-30 review's K2; ADR-0007's amendment of
// that date). A fake host sends every performEdit back as a point at the start of the block `latency`
// blocks after the main-thread drain that made it, with the drain every `every` blocks. The editor
// makes six rising edits on the gain `spacing` blocks apart, without gestures or each in a short one,
// or presses a boolean twice (High Wired Nerves' Generate counts each flip as a press). Nothing on the
// audio side may move back to an older value, every press must be heard exactly once, and a value
// the host sends of its own accord must still apply, echoes waiting or not.
KEEL_TEST(vst3_a_host_echo_of_an_edit_never_reverts_a_newer_one) {
    struct Outcome {
        bool ok = false;
        int reversions = 0; ///< blocks in which the gain stood below a value it had already reached
        int flips = 0;      ///< changes of the pressed boolean heard on the audio side
        float finalGain = 0.0f;
        bool genuineApplied = false;
    };
    constexpr std::uint32_t kGain = 0; // GainModel's table: gain 0..2, then the mute toggle
    constexpr std::uint32_t kMute = 1;
    constexpr int kBlocks = 160;
    constexpr int kGenuineBlock = 150; // the host's own value, long after every edit
    const auto run = [&](int latency, int every, int spacing, int pattern) {
        Outcome out;
        Rig rig(fv::definitionFor<GainModel>());
        if (!rig.ok() || !rig.start(48000.0, Block::kFrames)) {
            return out;
        }
        processor::ControlBridge& bridge = rig.instance().bridge();
        const params::Mapping gainMapping = rig.instance().parameters().at(kGain).mapping;
        struct Echo {
            int block;
            Vst::ParamID id;
            Vst::ParamValue value;
        };
        std::vector<Echo> echoes;
        std::size_t reported = 0;
        float highest = bridge.get(kGain);
        float lastMute = bridge.get(kMute);
        int edits = 0;
        for (int b = 0; b < kBlocks; ++b) {
            if (pattern < 2 && b >= 2 && (b - 2) % spacing == 0 && edits < 6) {
                if (pattern == 1) {
                    bridge.beginGesture(kGain);
                }
                bridge.set(kGain, 1.1f + 0.1f * static_cast<float>(edits)); // rising from above the default 1
                if (pattern == 1) {
                    bridge.endGesture(kGain);
                }
                ++edits;
            }
            if (pattern == 2 && (b == 2 || b == 2 + spacing)) {
                bridge.beginGesture(kMute);
                bridge.set(kMute, bridge.get(kMute) >= 0.5f ? 0.0f : 1.0f);
                bridge.endGesture(kMute);
            }
            if (b % every == 0) {
                fv::pumpMainThread(rig.object);
                for (; reported < rig.handler.edits.size(); ++reported) {
                    echoes.push_back(Echo{b + latency, rig.handler.edits[reported].first, rig.handler.edits[reported].second});
                }
            }
            Block block(true);
            for (const Echo& echo : echoes) {
                if (echo.block == b) {
                    block.params.add(echo.id, 0, echo.value);
                }
            }
            if (b == kGenuineBlock) {
                block.params.add(rig.paramId(static_cast<int>(kGain)), 0, static_cast<double>(gainMapping.toNormalized(0.05f)));
            }
            if (rig.processor->process(block.data) != St::kResultOk) {
                return out;
            }
            const float gain = rig.instance().pipeline().value(kGain);
            if (b < kGenuineBlock) {
                out.reversions += gain < highest ? 1 : 0;
                highest = gain > highest ? gain : highest;
            } else if (b == kGenuineBlock) {
                out.genuineApplied = gain == 0.05f;
            }
            const float mute = rig.instance().pipeline().value(kMute);
            out.flips += mute != lastMute ? 1 : 0;
            lastMute = mute;
            if (b == kGenuineBlock - 1) {
                out.finalGain = gain;
            }
        }
        out.ok = true;
        return out;
    };
    int configurations = 0;
    int reverting = 0;
    int wrongPresses = 0;
    int lostEdits = 0;
    int genuineLost = 0;
    int worstReversions = 0;
    int mostFlips = 0;
    for (int latency = 1; latency <= 16; ++latency) {
        for (const int every : {1, 12}) {
            for (const int spacing : {1, 12}) {
                for (int pattern = 0; pattern < 3; ++pattern) {
                    const Outcome o = run(latency, every, spacing, pattern);
                    KEEL_REQUIRE(o.ok);
                    ++configurations;
                    reverting += o.reversions > 0 ? 1 : 0;
                    worstReversions = o.reversions > worstReversions ? o.reversions : worstReversions;
                    genuineLost += o.genuineApplied ? 0 : 1;
                    if (pattern == 2) {
                        wrongPresses += o.flips != 2 ? 1 : 0;
                        mostFlips = o.flips > mostFlips ? o.flips : mostFlips;
                    } else {
                        lostEdits += o.finalGain != 1.1f + 0.1f * 5.0f ? 1 : 0;
                    }
                }
            }
        }
    }
    std::printf("    %d configurations (echo 1-16 blocks late, drain every 1 or 12, edits 1 or 12 apart): %d reverted "
                "(at most %d blocks), %d heard a press other than once (at most %d flips for 2 presses), %d lost the "
                "last edit, %d lost the host's own value\n",
                configurations, reverting, worstReversions, wrongPresses, mostFlips, lostEdits, genuineLost);
    KEEL_CHECK_EQ(reverting, 0);
    KEEL_CHECK_EQ(wrongPresses, 0);
    KEEL_CHECK_EQ(lostEdits, 0);
    KEEL_CHECK_EQ(genuineLost, 0);
}

// A host deactivates and reactivates with nothing changed. The adapter ran Model::configure every
// time until 2026-09-24, and a model that keeps state in what configure() allocates lost it (Bad
// Memory's learned memory, their D-045). A new block size still configures.
KEEL_TEST(vst3_an_unchanged_reactivation_does_not_configure_the_model_again) {
    Rig rig(fv::definitionFor<GainModel>());
    KEEL_REQUIRE(rig.ok());
    KEEL_REQUIRE(rig.start(48000.0, 64));
    const GainModel* model = rig.instance().modelAs<GainModel>();
    KEEL_REQUIRE(model != nullptr);
    KEEL_CHECK_EQ(model->configures(), 1u);
    const std::uint32_t resets = model->resets();
    KEEL_REQUIRE_EQ(rig.processor->setProcessing(0), St::kResultOk);
    KEEL_REQUIRE_EQ(rig.component->setActive(0), St::kResultOk);
    KEEL_REQUIRE_EQ(rig.component->setActive(1), St::kResultOk);
    KEEL_CHECK_EQ(model->configures(), 1u);
    KEEL_CHECK_EQ(model->resets(), resets + 1); // what it was playing is cleared all the same
    KEEL_REQUIRE_EQ(rig.component->setActive(0), St::kResultOk);
    Vst::ProcessSetup larger{Vst::kRealtime, Vst::kSample32, 128, 48000.0};
    KEEL_REQUIRE_EQ(rig.processor->setupProcessing(larger), St::kResultOk);
    KEEL_REQUIRE_EQ(rig.component->setActive(1), St::kResultOk);
    KEEL_CHECK_EQ(model->configures(), 2u);
}

#if KEEL_OS_WINDOWS
namespace {

/// Runs this thread's message loop, as a host's UI thread does, until `done` or `seconds` have passed.
/// Returns the seconds it ran.
double runMessageLoop(const std::function<bool()>& done, double seconds) {
    const auto start = std::chrono::steady_clock::now();
    const auto elapsed = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); };
    while (!done() && elapsed() < seconds) {
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE) != 0) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        Sleep(1);
    }
    return elapsed();
}

} // namespace

// A latency the model reports from process() - Spectral Scrambler's LIVE switch, automated with no
// editor open. VST3 has no main-thread callback; until 2026-09-24 nothing of Keel's ran on the host's
// UI thread without an editor, so the host was never told. The thread that initialised the plug-in now
// runs its main-thread work from its message loop: here nothing calls pumpMainThread.
KEEL_TEST(vst3_a_latency_reported_in_process_reaches_the_host_from_the_ui_thread_without_an_editor) {
    const unsigned attachedBefore = fv::detail::attachedOnThisThread();
    {
        Rig rig(fv::definitionFor<GainModel>());
        KEEL_REQUIRE(rig.ok());
        KEEL_REQUIRE(rig.start(48000.0, 64));
        KEEL_CHECK_EQ(fv::detail::attachedOnThisThread(), attachedBefore + 1);
        KEEL_CHECK(fv::detail::tickingOnThisThread());
        GainModel* model = rig.instance().modelAs<GainModel>();
        KEEL_REQUIRE(model != nullptr);
        const int restarts = rig.handler.restarts;
        model->changeLatencyInProcess(2048);
        Block block(true);
        KEEL_REQUIRE_EQ(rig.processor->process(block.data), St::kResultOk);
        KEEL_CHECK_EQ(rig.handler.restarts, restarts); // nothing from the audio thread

        const double waited = runMessageLoop([&] { return rig.handler.restarts > restarts; }, 2.0);
        KEEL_CHECK_EQ(rig.handler.restarts, restarts + 1);
        KEEL_CHECK((rig.handler.lastRestartFlags & Vst::kLatencyChanged) != 0);
        static_cast<void>(runMessageLoop([] { return false; }, 0.2)); // several more ticks
        KEEL_CHECK_EQ(rig.handler.restarts, restarts + 1);             // told once
        std::printf("    the UI thread's tick told the host after %.0f ms, with no editor and no pump\n", waited * 1000.0);

        // The host's restart: deactivate, reactivate, then ask for the latency.
        KEEL_REQUIRE_EQ(rig.processor->setProcessing(0), St::kResultOk);
        KEEL_REQUIRE_EQ(rig.component->setActive(0), St::kResultOk);
        KEEL_REQUIRE_EQ(rig.component->setActive(1), St::kResultOk);
        KEEL_CHECK_EQ(rig.processor->getLatencySamples(), 2048u);
        KEEL_CHECK_EQ(model->configures(), 2u); // configured for it
    }
    // terminate() detached it, and with nothing left on this thread the timer is gone.
    KEEL_CHECK_EQ(fv::detail::attachedOnThisThread(), attachedBefore);
    if (attachedBefore == 0) {
        KEEL_CHECK_FALSE(fv::detail::tickingOnThisThread());
    }
}

// A model's own Control work (Model::serviceControl): Virtual Theremin's camera moves its hands with no
// editor open (its KEEL_AUDIT.md §5.5, 2026-10-03). The UI thread's tick runs it, and what it edited
// reaches the host's handler in the same tick, gesture and all. Nothing here calls pumpMainThread.
KEEL_TEST(vst3_a_models_control_work_runs_on_the_ui_threads_tick_without_an_editor_and_reaches_the_host) {
    Rig rig(fv::definitionFor<ControlTickModel>());
    KEEL_REQUIRE(rig.ok());
    KEEL_REQUIRE(rig.start(48000.0, 64));
    ControlTickModel* model = rig.instance().modelAs<ControlTickModel>();
    KEEL_REQUIRE(model != nullptr);
    model->moveTo(1.5f);
    const double waited = runMessageLoop([&] { return rig.handler.performs > 0; }, 2.0);
    KEEL_CHECK(model->ticks() >= 1u);
    KEEL_CHECK_EQ(rig.handler.begins, 1);
    KEEL_CHECK(rig.handler.performs >= 1);
    KEEL_CHECK_EQ(rig.handler.lastId, rig.paramId(0));
    KEEL_CHECK_NEAR(rig.handler.lastValue, 0.75, 1e-6); // 1.5 on the gain's 0..2
    KEEL_CHECK_EQ(rig.handler.ends, 0);                 // the camera still holds it
    model->letGo();
    static_cast<void>(runMessageLoop([&] { return rig.handler.ends > 0; }, 2.0));
    KEEL_CHECK_EQ(rig.handler.ends, 1);
    std::printf("    the UI thread's tick moved the gain with no editor and no pump; the host heard it after %.0f ms, in %u tick(s)\n",
                waited * 1000.0, model->ticks());
}

namespace {

/// What reaches the base log while a test holds it (base::setLogSink); the default comes back after.
struct CapturedLog {
    std::vector<std::string> lines;
    CapturedLog() { base::setLogSink(&CapturedLog::sink, this); }
    ~CapturedLog() { base::setLogSink(nullptr, nullptr); }
    CapturedLog(const CapturedLog&) = delete;
    CapturedLog& operator=(const CapturedLog&) = delete;
    static void sink(base::LogLevel, std::string_view message, void* context) noexcept {
        static_cast<CapturedLog*>(context)->lines.emplace_back(message);
    }
    [[nodiscard]] std::size_t count(std::string_view text) const {
        std::size_t n = 0;
        for (const std::string& line : lines) {
            n += line.find(text) != std::string::npos ? 1u : 0u;
        }
        return n;
    }
};

} // namespace

// A host that flooded a block lost events without a trace: the adapter discarded push()'s result, and
// nothing ever drained a plug-in's realtime log (backlog, 2026-09-27). A block's drops are now one realtime
// log line, which the UI thread's tick writes to the log, editor or none.
KEEL_TEST(vst3_a_block_that_brings_more_events_than_the_stream_holds_is_reported) {
    CapturedLog log;
    Rig rig(fv::definitionFor<GainModel>());
    KEEL_REQUIRE(rig.ok());
    KEEL_REQUIRE(rig.start(48000.0, Block::kFrames));
    Block block(true);
    constexpr int kNotes = 1100; // the stream holds 1024
    for (int i = 0; i < kNotes; ++i) {
        Vst::Event on{};
        on.busIndex = 0;
        on.sampleOffset = i * (Block::kFrames - 1) / kNotes;
        on.type = Vst::Event::kNoteOnEvent;
        on.noteOn.channel = 0;
        on.noteOn.pitch = static_cast<St::int16>(24 + i % 72);
        on.noteOn.velocity = 0.8f;
        on.noteOn.noteId = i;
        block.events.events.push_back(on);
    }
    const std::string_view line = "more host events than the event stream holds";
    KEEL_REQUIRE_EQ(rig.processor->process(block.data), St::kResultOk);
    KEEL_CHECK_EQ(log.count(line), 0u); // nothing is formatted on the audio thread
    const double waited = runMessageLoop([&] { return log.count(line) > 0; }, 2.0);
    for (const std::string& written : log.lines) {
        std::printf("    %s\n", written.c_str());
    }
    std::printf("    the UI thread's tick wrote it after %.0f ms\n", waited * 1000.0);
    KEEL_CHECK_EQ(log.count(line), 1u);

    // A block the stream can hold says nothing more.
    Block small(true);
    KEEL_REQUIRE_EQ(rig.processor->process(small.data), St::kResultOk);
    static_cast<void>(runMessageLoop([] { return false; }, 0.2));
    KEEL_CHECK_EQ(log.count(line), 1u);
}

// ---- hosts that do things inside a component-handler call -------------------------------------------------
// Cardelli's Synthesizer made Live stop responding and then crash (KEEL SUPPORT 2026-12-07): the adapter
// called beginEdit/performEdit/endEdit, restartComponent and setDirty while it held the instance's
// non-recursive control mutex. A host that pumps its message loop inside such a call re-entered the
// adapter's 33 ms tick, which took the mutex again and failed its verification (the process ends); a host
// that waits inside one for its engine thread, which is in getState, waited for ever. These hosts do both.

namespace {

/// A component handler that runs `inside` from within performEdit and restartComponent (never nested in
/// itself), and records how the plug-in called it.
class BusyHandler final : public HostObject<BusyHandler, Vst::IComponentHandler, Vst::IComponentHandler2> {
public:
    bool query(const St::TUID requested, void** obj) { return match<Vst::IComponentHandler>(requested, obj) || match<Vst::IComponentHandler2>(requested, obj); }
    St::tresult PLUGIN_API beginEdit(Vst::ParamID) override {
        enter(false);
        ++begins;
        leave();
        return St::kResultOk;
    }
    St::tresult PLUGIN_API performEdit(Vst::ParamID, Vst::ParamValue value) override {
        enter(true);
        ++performs;
        lastValue = value;
        leave();
        return St::kResultOk;
    }
    St::tresult PLUGIN_API endEdit(Vst::ParamID) override {
        enter(false);
        ++ends;
        leave();
        return St::kResultOk;
    }
    St::tresult PLUGIN_API restartComponent(St::int32 flags) override {
        enter(true);
        ++restarts;
        lastRestartFlags = flags;
        leave();
        return St::kResultOk;
    }
    St::tresult PLUGIN_API setDirty(St::TBool) override {
        enter(false);
        ++dirtyCalls;
        leave();
        return St::kResultOk;
    }
    St::tresult PLUGIN_API requestOpenEditor(St::FIDString) override { return St::kResultOk; }
    St::tresult PLUGIN_API startGroupEdit() override { return St::kResultOk; }
    St::tresult PLUGIN_API finishGroupEdit() override { return St::kResultOk; }

    processor::Instance* instance = nullptr; ///< whose control mutex no call may arrive under
    std::function<void()> inside;
    int begins = 0;
    int performs = 0;
    int ends = 0;
    int restarts = 0;
    int dirtyCalls = 0;
    int underTheLock = 0; ///< calls that arrived while this thread held the control mutex
    int deepest = 0;      ///< how far calls nested inside one another
    St::int32 lastRestartFlags = 0;
    Vst::ParamValue lastValue = -1.0;

private:
    void enter(bool busy) {
        if (instance != nullptr && instance->controlMutex().heldByThisThread()) {
            ++underTheLock;
        }
        deepest = std::max(deepest, ++depth_);
        if (busy && depth_ == 1 && inside) {
            inside();
        }
    }
    void leave() { --depth_; }
    int depth_ = 0;
};

} // namespace

// (a) The host pumps its message loop inside performEdit, restartComponent and setDirty's neighbours: the
// adapter's tick runs again on the same thread, from inside the call.
KEEL_TEST(vst3_a_host_that_pumps_messages_inside_a_handler_call_is_never_called_under_the_control_mutex) {
    Rig rig(fv::definitionFor<GainModel>());
    KEEL_REQUIRE(rig.ok());
    KEEL_REQUIRE_EQ(rig.component->initialize(&rig.host), St::kResultOk);
    BusyHandler handler;
    handler.instance = &rig.instance();
    int pumps = 0;
    handler.inside = [&] {
        ++pumps;
        fv::pumpMainThread(rig.object);                                  // the tick, called directly
        static_cast<void>(runMessageLoop([] { return false; }, 0.08)); // and by the thread's timer
    };
    KEEL_REQUIRE_EQ(rig.controller->setComponentHandler(&handler), St::kResultOk);

    // Edits from the plug-in, delivered by its tick.
    processor::ControlBridge& bridge = rig.instance().bridge();
    bridge.beginGesture(0);
    bridge.set(0, 1.5f);
    bridge.endGesture(0);
    fv::pumpMainThread(rig.object);
    KEEL_CHECK_EQ(handler.begins, 1);
    KEEL_CHECK_EQ(handler.performs, 1);
    KEEL_CHECK_EQ(handler.ends, 1);
    KEEL_CHECK_NEAR(handler.lastValue, 0.75, 1e-6);
    KEEL_CHECK(handler.dirtyCalls >= 1);

    // A state the host sets: the values are rescanned, and only the values (the titles are the table's).
    MemoryStream stream;
    KEEL_REQUIRE_EQ(rig.component->getState(&stream), St::kResultOk);
    stream.position = 0;
    KEEL_REQUIRE_EQ(rig.component->setState(&stream), St::kResultOk);
    KEEL_CHECK_EQ(handler.restarts, 1);
    KEEL_CHECK_EQ(handler.lastRestartFlags, Vst::kParamValuesChanged);

    KEEL_CHECK(pumps >= 2);
    KEEL_CHECK_EQ(handler.underTheLock, 0);
    KEEL_CHECK_EQ(handler.deepest, 1); // the tick run from inside a call does not call the host again
    std::printf("    %d pumps inside handler calls; %d calls under the control mutex\n", pumps, handler.underTheLock);
    KEEL_CHECK_EQ(rig.controller->setComponentHandler(nullptr), St::kResultOk);
}

// (b) The host waits inside performEdit and restartComponent for its engine thread, which is saving the
// plug-in's state. Bounded here at three seconds a wait, so that a failure is a failure, not a hang.
KEEL_TEST(vst3_a_host_that_waits_inside_a_handler_call_for_a_thread_in_getstate_does_not_deadlock) {
    Rig rig(fv::definitionFor<GainModel>());
    KEEL_REQUIRE(rig.ok());
    KEEL_REQUIRE_EQ(rig.component->initialize(&rig.host), St::kResultOk);
    BusyHandler handler;
    handler.instance = &rig.instance();
    std::vector<std::thread> engines;
    int waits = 0;
    int stuck = 0;
    double longest = 0.0;
    handler.inside = [&] {
        ++waits;
        auto saved = std::make_shared<std::atomic<bool>>(false);
        engines.emplace_back([component = rig.component, saved] {
            MemoryStream state;
            static_cast<void>(component->getState(&state));
            saved->store(true, std::memory_order_release);
        });
        const auto start = std::chrono::steady_clock::now();
        const auto elapsed = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); };
        while (!saved->load(std::memory_order_acquire) && elapsed() < 3.0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        longest = std::max(longest, elapsed());
        stuck += saved->load(std::memory_order_acquire) ? 0 : 1;
    };
    KEEL_REQUIRE_EQ(rig.controller->setComponentHandler(&handler), St::kResultOk);

    processor::ControlBridge& bridge = rig.instance().bridge();
    bridge.beginGesture(0);
    bridge.set(0, 0.5f);
    bridge.endGesture(0);
    fv::pumpMainThread(rig.object);
    KEEL_CHECK_EQ(handler.performs, 1);

    MemoryStream stream;
    KEEL_REQUIRE_EQ(rig.component->getState(&stream), St::kResultOk);
    stream.position = 0;
    KEEL_REQUIRE_EQ(rig.component->setState(&stream), St::kResultOk);
    KEEL_CHECK_EQ(handler.restarts, 1);

    for (std::thread& engine : engines) {
        engine.join(); // a thread that was stuck gets the mutex once the call above let go of it
    }
    KEEL_CHECK_EQ(waits, 2);
    KEEL_CHECK_EQ(stuck, 0);
    KEEL_CHECK_EQ(handler.underTheLock, 0);
    std::printf("    %d waits inside handler calls for a thread in getState; %d never ended; the longest took %.1f ms\n", waits, stuck,
                longest * 1000.0);
    KEEL_CHECK_EQ(rig.controller->setComponentHandler(nullptr), St::kResultOk);
}

// The tick on the host's UI thread never waits for the control mutex: another thread that holds it (a
// host's engine in a long getState) makes the tick skip, and the next tick delivers what waited.
KEEL_TEST(vst3_the_ui_threads_tick_skips_rather_than_waits_while_another_thread_holds_the_control_mutex) {
    Rig rig(fv::definitionFor<GainModel>());
    KEEL_REQUIRE(rig.ok());
    KEEL_REQUIRE_EQ(rig.component->initialize(&rig.host), St::kResultOk);
    KEEL_REQUIRE_EQ(rig.controller->setComponentHandler(&rig.handler), St::kResultOk);
    processor::ControlBridge& bridge = rig.instance().bridge();
    bridge.beginGesture(0);
    bridge.set(0, 1.0f);
    bridge.endGesture(0);

    std::atomic<bool> holding{false};
    std::atomic<bool> release{false};
    std::thread engine([&] {
        base::LockGuard lock(rig.instance().controlMutex());
        holding.store(true, std::memory_order_release);
        const auto start = std::chrono::steady_clock::now();
        while (!release.load(std::memory_order_acquire) && std::chrono::steady_clock::now() - start < std::chrono::seconds(3)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    while (!holding.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const auto start = std::chrono::steady_clock::now();
    fv::pumpMainThread(rig.object);
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    const int performsWhileHeld = rig.handler.performs;
    release.store(true, std::memory_order_release);
    engine.join();
    KEEL_CHECK(took < 1.0);
    KEEL_CHECK_EQ(performsWhileHeld, 0);
    fv::pumpMainThread(rig.object);
    KEEL_CHECK_EQ(rig.handler.begins, 1);
    KEEL_CHECK_EQ(rig.handler.performs, 1);
    KEEL_CHECK_EQ(rig.handler.ends, 1);
    std::printf("    the tick returned after %.1f ms while another thread held the mutex\n", took * 1000.0);
    KEEL_CHECK_EQ(rig.controller->setComponentHandler(nullptr), St::kResultOk);
}
#endif

KEEL_TEST(vst3_note_expression_is_described) {
    Rig rig(fv::definitionFor<ProbeModel>());
    KEEL_REQUIRE(rig.ok());
    Vst::INoteExpressionController* expressions = nullptr;
    KEEL_REQUIRE_EQ(rig.object->queryInterface(Vst::INoteExpressionController::iid, reinterpret_cast<void**>(&expressions)), St::kResultOk);
    KEEL_CHECK_EQ(expressions->getNoteExpressionCount(0, 0), 6);
    KEEL_CHECK_EQ(expressions->getNoteExpressionCount(1, 0), 0);
    Vst::NoteExpressionTypeInfo info{};
    KEEL_REQUIRE_EQ(expressions->getNoteExpressionInfo(0, 0, 0, info), St::kResultOk);
    KEEL_CHECK_EQ(info.typeId, static_cast<Vst::NoteExpressionTypeID>(Vst::kTuningTypeID));
    KEEL_CHECK((info.flags & Vst::NoteExpressionTypeInfo::kIsBipolar) != 0);
    KEEL_CHECK_NEAR(info.valueDesc.defaultValue, 0.5, 1e-9);
    Vst::String128 text{};
    KEEL_REQUIRE_EQ(expressions->getNoteExpressionStringByValue(0, 0, Vst::kTuningTypeID, 0.75, text), St::kResultOk);
    KEEL_CHECK(ascii(text).find("60.00") != std::string::npos);
    Vst::NoteExpressionValue value = 0.0;
    setString(text, "-12");
    KEEL_REQUIRE_EQ(expressions->getNoteExpressionValueByString(0, 0, Vst::kTuningTypeID, text, value), St::kResultOk);
    KEEL_CHECK_NEAR(value, 0.5 - 12.0 / 240.0, 1e-9);
    KEEL_REQUIRE_EQ(expressions->getNoteExpressionStringByValue(0, 0, Vst::kVolumeTypeID, 0.25, text), St::kResultOk);
    KEEL_CHECK(ascii(text).find("+0.0 dB") != std::string::npos);
    expressions->release();
    Vst::INoteExpressionPhysicalUIMapping* physical = nullptr;
    KEEL_REQUIRE_EQ(rig.object->queryInterface(Vst::INoteExpressionPhysicalUIMapping::iid, reinterpret_cast<void**>(&physical)), St::kResultOk);
    Vst::PhysicalUIMap map[3] = {{Vst::kPUIXMovement, 0}, {Vst::kPUIYMovement, 0}, {Vst::kPUIPressure, 0}};
    Vst::PhysicalUIMapList list{3, map};
    KEEL_CHECK_EQ(physical->getPhysicalUIMapping(0, 0, list), St::kResultTrue);
    KEEL_CHECK_EQ(map[0].noteExpressionTypeID, static_cast<Vst::NoteExpressionTypeID>(Vst::kTuningTypeID));
    physical->release();
    // The gain model has a note port too; a model without one offers no MIDI mapping (checked on the spec).
    KEEL_CHECK_EQ(GainModel::spec().notePorts.size(), std::size_t{2});
}

KEEL_TEST(vst3_reference_chain_bundle_definition_is_complete) {
    fv::Definition& definition = fv::definitionFor<examples::ReferenceChain>();
    KEEL_CHECK_EQ(definition.subCategories, std::string("Instrument|Synth"));
    KEEL_CHECK_EQ(definition.versionText.empty(), false);
    bool zero = true;
    for (const char c : definition.classId) {
        zero = zero && c == 0;
    }
    KEEL_CHECK_FALSE(zero);
    Rig rig(definition);
    KEEL_REQUIRE(rig.ok());
    KEEL_CHECK_EQ(rig.component->getBusCount(Vst::kAudio, Vst::kInput), 0);
    KEEL_CHECK_EQ(rig.component->getBusCount(Vst::kAudio, Vst::kOutput), 1);
    // The event input Ableton Live 12 requires of an instrument (docs/hosts/README.md, 2026-09-18), and
    // with it the 16 x 130 MIDI controller parameters the wrapper publishes for a MIDI 1.0 port.
    KEEL_CHECK_EQ(rig.component->getBusCount(Vst::kEvent, Vst::kInput), 1);
    KEEL_CHECK_EQ(rig.controller->getParameterCount(), static_cast<St::int32>(rig.instance().parameters().size() + 16 * 130));
    KEEL_REQUIRE(rig.start(48000.0, Block::kFrames));
    Block block(false);
    KEEL_REQUIRE_EQ(rig.processor->process(block.data), St::kResultOk);
    float energy = 0.0f;
    for (St::int32 f = 0; f < Block::kFrames; ++f) {
        energy += block.out[0][f] * block.out[0][f];
    }
    KEEL_CHECK(energy > 0.0f); // the oscillator runs
#if KEEL_HAS_UI
    KEEL_CHECK(definition.createEditor == nullptr); // the bundle target registers it, the test did not
#endif
}

#if KEEL_HAS_UI
namespace {
class HeldKey final : public ui::Element {
public:
    std::uint32_t downs=0,ups=0,repeats=0;
    HeldKey(){setFocusable(true);}
    bool onKey(const ui::KeyEvent& event) override {
        if(event.key!=ui::Key::A)return false;
        if(event.kind==ui::KeyKind::Down){++downs;if(event.repeat)++repeats;return true;}
        if(event.kind==ui::KeyKind::Up){++ups;return true;}
        return false;
    }
};
class TypingEditor final : public ui::Editor {
public:
    using ui::Editor::Editor;
    static inline TypingEditor* live=nullptr;
    ui::TextField* field=nullptr;
    HeldKey* held=nullptr;
    void build() override {live=this;field=&scene().root().emplace<ui::TextField>();held=&scene().root().emplace<HeldKey>();scene().setFocus(field);}
    ~TypingEditor() override {live=nullptr;}
};
}
KEEL_TEST(vst3_host_forwarded_typing_edits_text_and_preserves_host_shortcuts) {
    auto& definition=fv::definitionFor<examples::ReferenceChain>();const auto previous=definition.createEditor;
    definition.createEditor=&ui::makeEditor<TypingEditor>;
    {
        Rig rig(definition);KEEL_REQUIRE(rig.ok());KEEL_REQUIRE_EQ(rig.component->initialize(&rig.host),St::kResultOk);
        auto* view=rig.controller->createView(Vst::ViewType::kEditor);KEEL_REQUIRE(view && TypingEditor::live);
        HWND parent=CreateWindowExW(0,L"STATIC",L"VST3 typing test",WS_OVERLAPPEDWINDOW,0,0,800,600,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        KEEL_REQUIRE(parent);KEEL_REQUIRE_EQ(view->attached(parent,St::kPlatformTypeHWND),St::kResultOk);
        auto* field=TypingEditor::live->field;
        for(const auto c:std::u16string(u"Orbit 24")) KEEL_CHECK_EQ(view->onKeyDown(c,0,0),St::kResultTrue);
        KEEL_CHECK_EQ(field->text(),std::string("Orbit 24"));
        KEEL_CHECK_EQ(view->onKeyDown(0,St::KEY_BACK,0),St::kResultTrue);KEEL_CHECK_EQ(field->text(),std::string("Orbit 2"));
        KEEL_CHECK_EQ(view->onKeyDown(u'a',0,St::kCommandKey),St::kResultTrue);
        KEEL_CHECK_EQ(view->onKeyDown(u'Z',0,St::kShiftKey),St::kResultTrue);KEEL_CHECK_EQ(field->text(),std::string("Z"));
        KEEL_CHECK_EQ(view->onKeyDown(u'\u00e9',0,0),St::kResultTrue);KEEL_CHECK_EQ(field->text(),std::string("Z\xc3\xa9"));
        KEEL_CHECK_EQ(view->onKeyDown(static_cast<St::char16>(0xd83c),0,0),St::kResultTrue);
        KEEL_CHECK_EQ(view->onKeyDown(static_cast<St::char16>(0xdfb9),0,0),St::kResultTrue);
        KEEL_CHECK_EQ(field->text(),std::string("Z\xc3\xa9\xf0\x9f\x8e\xb9"));
        const auto intact=field->text();
        KEEL_CHECK_EQ(view->onKeyDown(0,St::KEY_F5,0),St::kResultFalse);
        KEEL_CHECK_EQ(view->onKeyDown(u'q',0,St::kCommandKey),St::kResultFalse);KEEL_CHECK_EQ(field->text(),intact);
        SendMessageW(GetWindow(parent,GW_CHILD),WM_CHAR,L'x',0);KEEL_CHECK_EQ(field->text(),intact);
        KEEL_CHECK_EQ(SendMessageW(GetWindow(parent,GW_CHILD),WM_GETDLGCODE,0,0),static_cast<LRESULT>(0));
        KEEL_CHECK_EQ(view->onFocus(false),St::kResultOk);KEEL_CHECK_EQ(view->onKeyDown(u'x',0,0),St::kResultFalse);
        auto* held=TypingEditor::live->held;TypingEditor::live->scene().setFocus(held);
        KEEL_CHECK_EQ(view->onKeyDown(u'a',0,0),St::kResultTrue);
        KEEL_CHECK_EQ(view->onKeyDown(u'a',0,0),St::kResultTrue);KEEL_CHECK_EQ(held->downs,2u);KEEL_CHECK_EQ(held->repeats,1u);
        KEEL_CHECK_EQ(view->onKeyUp(u'a',0,0),St::kResultTrue);KEEL_CHECK_EQ(held->ups,1u);
        KEEL_CHECK_EQ(view->onKeyDown(u'a',0,0),St::kResultTrue);KEEL_CHECK_EQ(held->repeats,1u);
        KEEL_CHECK_EQ(view->onFocus(false),St::kResultOk);KEEL_CHECK_EQ(held->ups,2u);
        KEEL_CHECK_EQ(view->removed(),St::kResultOk);view->release();DestroyWindow(parent);
    }
    definition.createEditor=previous;
}

// The host's frame: its window made before the view is attached (formats/testing/host_frame.hpp).
using keel::formats::testing::allocate;
using keel::formats::testing::clientOf;
using keel::formats::testing::createHostFrame;
using keel::formats::testing::PerMonitorThread;
using keel::formats::testing::Pixels;

KEEL_TEST(vst3_view_hosts_the_editor) {
    const PerMonitorThread aware;
    fv::Definition& definition = fv::definitionFor<examples::ReferenceChain>();
    const fv::EditorFactory previous = definition.createEditor;
    definition.createEditor = &ui::makeEditor<examples::ReferenceChainEditor>;
    {
        Rig rig(definition);
        KEEL_REQUIRE(rig.ok());
        KEEL_REQUIRE_EQ(rig.component->initialize(&rig.host), St::kResultOk);
        KEEL_CHECK(rig.controller->createView("something else") == nullptr);
        St::IPlugView* view = rig.controller->createView(Vst::ViewType::kEditor);
        KEEL_REQUIRE(view != nullptr);
        KEEL_CHECK_EQ(view->isPlatformTypeSupported(St::kPlatformTypeHWND), St::kResultTrue);
        KEEL_CHECK_EQ(view->isPlatformTypeSupported(St::kPlatformTypeNSView), St::kResultFalse);
        KEEL_CHECK_EQ(view->canResize(), St::kResultTrue); // the chain's editor zooms
        St::IPlugViewContentScaleSupport* scaling = nullptr;
        KEEL_REQUIRE_EQ(view->queryInterface(St::IPlugViewContentScaleSupport::iid, reinterpret_cast<void**>(&scaling)), St::kResultOk);
        // The host's order: the scale of the frame the view will go in, the size, the frame at that
        // size, and only then attached().
        HWND parent = createHostFrame();
        KEEL_REQUIRE(parent != nullptr);
        KEEL_CHECK_EQ(scaling->setContentScaleFactor(static_cast<float>(GetDpiForWindow(parent)) / 96.0f), St::kResultTrue);
        scaling->release();
        St::ViewRect rect;
        KEEL_REQUIRE_EQ(view->getSize(&rect), St::kResultOk);
        KEEL_CHECK(rect.getWidth() > 100 && rect.getHeight() > 100);
        KEEL_REQUIRE(allocate(parent, rect.getWidth(), rect.getHeight()));
        KEEL_CHECK_EQ(view->attached(parent, St::kPlatformTypeHWND), St::kResultOk);
        KEEL_CHECK_EQ(view->attached(parent, St::kPlatformTypeHWND), St::kResultFalse); // already attached
        St::ViewRect attachedAt;
        KEEL_REQUIRE_EQ(view->getSize(&attachedAt), St::kResultOk);
        KEEL_CHECK(attachedAt.getWidth() == rect.getWidth() && attachedAt.getHeight() == rect.getHeight());
        KEEL_CHECK(clientOf(GetWindow(parent, GW_CHILD)) == clientOf(parent)); // the editor covers the frame
        St::ViewRect same = rect;
        KEEL_CHECK_EQ(view->onSize(&same), St::kResultOk);
        // Too small for the zoom range: the constraint answers the smallest size, in proportion, and
        // gives the same answer when asked again.
        St::ViewRect tiny(0, 0, 10, 10);
        KEEL_CHECK_EQ(view->checkSizeConstraint(&tiny), St::kResultOk);
        KEEL_CHECK(tiny.getWidth() >= rect.getWidth() * 3 / 4 - 1 && tiny.getWidth() <= rect.getWidth() * 3 / 4 + 1);
        St::ViewRect again = tiny;
        KEEL_CHECK_EQ(view->checkSizeConstraint(&again), St::kResultOk);
        KEEL_CHECK(again.getWidth() == tiny.getWidth() && again.getHeight() == tiny.getHeight());
        // The host resizes its frame first and tells the view last.
        KEEL_REQUIRE(allocate(parent, tiny.getWidth(), tiny.getHeight()));
        KEEL_CHECK_EQ(view->onSize(&tiny), St::kResultOk);
        St::ViewRect now;
        KEEL_REQUIRE_EQ(view->getSize(&now), St::kResultOk);
        KEEL_CHECK(now.getWidth() == tiny.getWidth() && now.getHeight() == tiny.getHeight());
        KEEL_CHECK(clientOf(GetWindow(parent, GW_CHILD)) == (Pixels{tiny.getWidth(), tiny.getHeight()}));
        KEEL_CHECK(clientOf(GetWindow(parent, GW_CHILD)) == clientOf(parent));
        KEEL_CHECK(GetWindow(parent, GW_CHILD) != nullptr);
        KEEL_CHECK_EQ(view->removed(), St::kResultOk);
        KEEL_CHECK(GetWindow(parent, GW_CHILD) == nullptr);
        KEEL_CHECK_EQ(view->release(), 0u);
        DestroyWindow(parent);
    }
    definition.createEditor = previous;
}

namespace {

/// 300 x 200 device-independent pixels: all an editor needs to have a preferred size.
class SizedBlock final : public ui::Element {
public:
    ui::Size measure(const ui::BoxConstraints& constraints) override { return constraints.constrain({300.0f, 200.0f}); }
};

/// An editor that reflows between its preferred 300 x 200 and 900 x 700.
class ReflowingEditor final : public ui::Editor {
public:
    using ui::Editor::Editor;
    void build() override {
        ui::SizePolicy policy;
        policy.resizing = ui::Resizing::Reflow;
        policy.maximum = {900.0f, 700.0f};
        setSizePolicy(policy);
        scene().root().emplace<SizedBlock>();
    }
};

/// The host's frame around a view: records resize requests and, like a host, sizes its own window
/// (`window`, when a test gives it one) and then calls onSize. The knobs make it a host that
/// refuses, that agrees without a word, that grants another size than it was asked for, or that
/// reaches back into the view from inside the request.
class Frame final : public HostObject<Frame, St::IPlugFrame> {
public:
    bool query(const St::TUID requested, void** obj) { return match<St::IPlugFrame>(requested, obj); }
    St::tresult PLUGIN_API resizeView(St::IPlugView* view, St::ViewRect* newSize) override {
        ++requests;
        last = *newSize;
        if (inside) {
            inside(view);
        }
        if (!accept) {
            return St::kResultFalse;
        }
        St::ViewRect granted = grant.getWidth() > 0 ? grant : *newSize;
        if (window != nullptr) {
            static_cast<void>(allocate(window, granted.getWidth(), granted.getHeight()));
        }
        if (callOnSize) {
            static_cast<void>(view->onSize(&granted));
        }
        return St::kResultTrue;
    }
    St::uint32 PLUGIN_API release() override {
        const St::uint32 left = HostObject::release();
        fewest = std::min(fewest, left);
        return left;
    }
    St::uint32 fewest = ~0u; ///< the fewest references it has been left with: zero is a frame let go
    int requests = 0;
    St::ViewRect last;
    bool accept = true;
    bool callOnSize = true;
    HWND window = nullptr;                         ///< the host's own window, sized when it agrees
    St::ViewRect grant{0, 0, 0, 0};                ///< when not empty, the size it grants whatever was asked
    std::function<void(St::IPlugView*)> inside;    ///< run inside every request, before the answer
};

} // namespace

KEEL_TEST(vst3_view_resizes_through_its_frame_and_the_state_keeps_the_size) {
    const PerMonitorThread aware;
    fv::Definition& definition = fv::definitionFor<examples::ReferenceChain>();
    const fv::EditorFactory previous = definition.createEditor;
    definition.createEditor = &ui::makeEditor<ReflowingEditor>;
    std::vector<std::byte> saved;
    {
        Rig rig(definition);
        KEEL_REQUIRE(rig.ok());
        KEEL_REQUIRE_EQ(rig.component->initialize(&rig.host), St::kResultOk);
        St::IPlugView* view = rig.controller->createView(Vst::ViewType::kEditor);
        KEEL_REQUIRE(view != nullptr);
        KEEL_CHECK_EQ(view->canResize(), St::kResultTrue);
        St::IPlugViewContentScaleSupport* scaling = nullptr;
        KEEL_REQUIRE_EQ(view->queryInterface(St::IPlugViewContentScaleSupport::iid, reinterpret_cast<void**>(&scaling)), St::kResultOk);
        KEEL_CHECK_EQ(scaling->setContentScaleFactor(1.0f), St::kResultTrue);
        St::ViewRect rect;
        KEEL_REQUIRE_EQ(view->getSize(&rect), St::kResultOk);
        KEEL_CHECK_EQ(rect.getWidth(), 300);
        KEEL_CHECK_EQ(rect.getHeight(), 200);
        // Each axis is held between the preferred size and the maximum, on its own.
        St::ViewRect wide(0, 0, 5000, 100);
        KEEL_CHECK_EQ(view->checkSizeConstraint(&wide), St::kResultOk);
        KEEL_CHECK_EQ(wide.getWidth(), 900);
        KEEL_CHECK_EQ(wide.getHeight(), 200);

        // The host makes its frame at the size getSize gave, before attached().
        Frame frame;
        KEEL_CHECK_EQ(view->setFrame(&frame), St::kResultOk);
        HWND parent = createHostFrame();
        KEEL_REQUIRE(parent != nullptr);
        frame.window = parent;
        KEEL_REQUIRE(allocate(parent, rect.getWidth(), rect.getHeight()));
        KEEL_CHECK_EQ(view->attached(parent, St::kPlatformTypeHWND), St::kResultOk);
        const HWND child = GetWindow(parent, GW_CHILD);
        KEEL_REQUIRE(child != nullptr);
        const float scale = static_cast<float>(GetDpiForWindow(child)) / 96.0f;
        // Told 1 before attaching, a view on a monitor at another scale asks its frame for the size that
        // keeps its layout, from inside attached(), where IPlugView allows it.
        KEEL_CHECK_EQ(frame.requests, scale != 1.0f ? 1 : 0);
        KEEL_CHECK(clientOf(child) == clientOf(parent));
        KEEL_CHECK_EQ(clientOf(child).width, static_cast<LONG>(std::lround(300.0f * scale)));
        KEEL_CHECK_EQ(rig.instance().editorState().width, 0.0f); // opening is nobody's choice

        // The host drags its frame, checks the size, resizes itself and tells the view.
        St::ViewRect drag(0, 0, static_cast<St::int32>(std::lround(640.0f * scale)), static_cast<St::int32>(std::lround(480.0f * scale)));
        KEEL_CHECK_EQ(view->checkSizeConstraint(&drag), St::kResultOk);
        KEEL_REQUIRE(allocate(parent, drag.getWidth(), drag.getHeight()));
        KEEL_CHECK_EQ(view->onSize(&drag), St::kResultOk);
        KEEL_CHECK(clientOf(child) == (Pixels{drag.getWidth(), drag.getHeight()}));
        KEEL_CHECK(clientOf(child) == clientOf(parent));
        KEEL_CHECK_NEAR(rig.instance().editorState().width, 640.0f, 1.0f);

        // The product asks for a size: the frame is asked, resizes itself and calls onSize, and the
        // editor takes it.
        const int before = frame.requests;
        rig.instance().host().requestResize(500u, 400u);
        KEEL_CHECK_EQ(frame.requests, before + 1);
        KEEL_CHECK_EQ(clientOf(child).width, static_cast<LONG>(std::lround(500.0f * scale)));
        KEEL_CHECK(clientOf(child) == clientOf(parent));
        KEEL_CHECK_NEAR(rig.instance().editorState().width, 500.0f, 1.0f);
        // A host that accepts without calling onSize still gets the editor at the size its frame took.
        frame.callOnSize = false;
        rig.instance().host().requestResize(700u, 500u);
        KEEL_CHECK_EQ(clientOf(child).width, static_cast<LONG>(std::lround(700.0f * scale)));
        KEEL_CHECK(clientOf(child) == clientOf(parent));
        KEEL_CHECK_NEAR(rig.instance().editorState().width, 700.0f, 1.0f);
        // A host that refuses leaves the editor as it was.
        frame.accept = false;
        rig.instance().host().requestResize(320u, 220u);
        KEEL_CHECK_EQ(clientOf(child).width, static_cast<LONG>(std::lround(700.0f * scale)));
        KEEL_CHECK(clientOf(child) == clientOf(parent));
        KEEL_CHECK_NEAR(rig.instance().editorState().width, 700.0f, 1.0f);

        KEEL_CHECK_EQ(view->removed(), St::kResultOk);
        scaling->release();
        KEEL_CHECK_EQ(view->release(), 0u);
        DestroyWindow(parent);
        saved = rig.instance().saveBytes(processor::StateContext::Project);
    }
    {
        // The project reopens: the editor opens at the layout it was left at, at the host's scale.
        Rig rig(definition);
        KEEL_REQUIRE(rig.ok());
        KEEL_REQUIRE_EQ(rig.component->initialize(&rig.host), St::kResultOk);
        KEEL_REQUIRE(rig.instance().loadBytes(saved, processor::StateContext::Project).ok());
        St::IPlugView* view = rig.controller->createView(Vst::ViewType::kEditor);
        KEEL_REQUIRE(view != nullptr);
        St::IPlugViewContentScaleSupport* scaling = nullptr;
        KEEL_REQUIRE_EQ(view->queryInterface(St::IPlugViewContentScaleSupport::iid, reinterpret_cast<void**>(&scaling)), St::kResultOk);
        KEEL_CHECK_EQ(scaling->setContentScaleFactor(2.0f), St::kResultTrue);
        St::ViewRect rect;
        KEEL_REQUIRE_EQ(view->getSize(&rect), St::kResultOk);
        KEEL_CHECK_EQ(rect.getWidth(), 1400);
        KEEL_CHECK_EQ(rect.getHeight(), 1000);
        scaling->release();
        KEEL_CHECK_EQ(view->release(), 0u);
    }
    definition.createEditor = previous;
}

namespace {

/// An editor that states no size policy: fixed at its preferred 300 x 200, as every editor was before M64.
class FixedEditor final : public ui::Editor {
public:
    using ui::Editor::Editor;
    void build() override { scene().root().emplace<SizedBlock>(); }
};

} // namespace

KEEL_TEST(vst3_view_keeps_a_fixed_editor_at_its_size) {
    fv::Definition& definition = fv::definitionFor<examples::ReferenceChain>();
    const fv::EditorFactory previous = definition.createEditor;
    definition.createEditor = &ui::makeEditor<FixedEditor>;
    {
        Rig rig(definition);
        KEEL_REQUIRE(rig.ok());
        KEEL_REQUIRE_EQ(rig.component->initialize(&rig.host), St::kResultOk);
        St::IPlugView* view = rig.controller->createView(Vst::ViewType::kEditor);
        KEEL_REQUIRE(view != nullptr);
        St::IPlugViewContentScaleSupport* scaling = nullptr;
        KEEL_REQUIRE_EQ(view->queryInterface(St::IPlugViewContentScaleSupport::iid, reinterpret_cast<void**>(&scaling)), St::kResultOk);
        KEEL_CHECK_EQ(scaling->setContentScaleFactor(1.5f), St::kResultTrue);
        KEEL_CHECK_EQ(view->canResize(), St::kResultFalse);
        St::ViewRect rect;
        KEEL_REQUIRE_EQ(view->getSize(&rect), St::kResultOk);
        KEEL_CHECK_EQ(rect.getWidth(), 450);
        KEEL_CHECK_EQ(rect.getHeight(), 300);
        St::ViewRect other(0, 0, 10, 10);
        KEEL_CHECK_EQ(view->checkSizeConstraint(&other), St::kResultOk);
        KEEL_CHECK_EQ(other.getWidth(), 450);
        KEEL_CHECK_EQ(other.getHeight(), 300);
        St::ViewRect same = rect;
        KEEL_CHECK_EQ(view->onSize(&same), St::kResultOk);
        // Not attached, there is no window to give another size to, and the editor would not open
        // at it: refused. (Attached, it covers what the host gives and asks for its own size:
        // vst3_view_covers_the_frame_the_host_made_before_it_attached.)
        St::ViewRect bigger(0, 0, 900, 600);
        KEEL_CHECK_EQ(view->onSize(&bigger), St::kResultFalse);
        St::ViewRect unchanged;
        KEEL_REQUIRE_EQ(view->getSize(&unchanged), St::kResultOk);
        KEEL_CHECK(unchanged.getWidth() == 450 && unchanged.getHeight() == 300);
        // Nor can the product ask for another size, and nothing is recorded for the project.
        rig.instance().host().requestResize(600u, 400u);
        KEEL_CHECK_EQ(rig.instance().editorState().width, 0.0f);
        scaling->release();
        KEEL_CHECK_EQ(view->release(), 0u);
    }
    definition.createEditor = previous;
}

namespace {

/// How wide ThemedBlock is, in the theme on show.
constexpr ui::ThemeKey kBlockWidth = ui::themeKey("metric.test.blockWidth");

/// 200 device-independent pixels high, and 300 wide unless the theme says otherwise.
class ThemedBlock final : public ui::Element {
public:
    ui::Size measure(const ui::BoxConstraints& constraints) override {
        return constraints.constrain({theme().metric(kBlockWidth, 300.0f), 200.0f});
    }
    void onThemeChanged() override { requestLayout(); }
};

/// An editor offering two appearances that want two sizes: narrow, its default, and wide.
class AppearingEditor final : public ui::Editor {
public:
    using ui::Editor::Editor;
    void build() override {
        ui::Theme wide = ui::Theme::defaultDark();
        wide.setMetric(kBlockWidth, 500.0f);
        appearance().offer({{"narrow", "Narrow", ui::Theme::defaultDark()}, {"wide", "Wide", wide}});
        scene().root().emplace<ThemedBlock>();
    }
};

/// APPDATA pointed at a folder of the test's own while it lives: a person's choices are read from
/// there, and nobody's own is read or written.
struct OwnUserData {
    std::filesystem::path path;
    std::wstring previous;
    bool had = false;
    OwnUserData() {
        std::error_code ec;
        path = std::filesystem::temp_directory_path(ec) / ("keel-vst3-user-data-" + std::to_string(GetCurrentProcessId()));
        std::filesystem::create_directories(path, ec);
        if (const wchar_t* was = _wgetenv(L"APPDATA"); was != nullptr) {
            previous = was;
            had = true;
        }
        _wputenv_s(L"APPDATA", path.c_str());
    }
    ~OwnUserData() {
        _wputenv_s(L"APPDATA", had ? previous.c_str() : L"");
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
    OwnUserData(const OwnUserData&) = delete;
    OwnUserData& operator=(const OwnUserData&) = delete;
};

} // namespace

KEEL_TEST(vst3_view_opens_the_editor_in_the_appearance_the_person_chose) {
    // The person chose the wide appearance in an earlier session. The view opens in it, at its size,
    // because the adapter remembers the choice before it asks the editor how big it is.
    const OwnUserData userData;
    fv::Definition& definition = fv::definitionFor<examples::ReferenceChain>();
    const fv::EditorFactory previous = definition.createEditor;
    definition.createEditor = &ui::makeEditor<AppearingEditor>;
    {
        Rig rig(definition);
        KEEL_REQUIRE(rig.ok());
        KEEL_REQUIRE_EQ(rig.component->initialize(&rig.host), St::kResultOk);
        const processor::Spec& spec = rig.instance().spec();
        const std::string file =
            ui::interfacePreferencesFileFor(spec.vendor != nullptr ? spec.vendor : "", spec.name != nullptr ? spec.name : "");
        KEEL_REQUIRE(file.rfind(base::utf8FromPath(userData.path), 0) == 0); // the test's own folder
        const base::NonRealtime nrt;
        std::error_code ec;
        std::filesystem::create_directories(base::pathFromUtf8(file).parent_path(), ec);
        constexpr std::string_view kWide = "{\"appearance\": \"wide\"}";
        KEEL_REQUIRE(base::writeFile(nrt, file.c_str(), std::as_bytes(std::span<const char>(kWide.data(), kWide.size()))).ok());
        const auto sizeOfNewView = [&rig] {
            St::IPlugView* view = rig.controller->createView(Vst::ViewType::kEditor);
            St::ViewRect rect;
            if (view == nullptr) {
                return rect;
            }
            St::IPlugViewContentScaleSupport* scaling = nullptr;
            if (view->queryInterface(St::IPlugViewContentScaleSupport::iid, reinterpret_cast<void**>(&scaling)) == St::kResultOk) {
                static_cast<void>(scaling->setContentScaleFactor(1.0f));
                scaling->release();
            }
            static_cast<void>(view->getSize(&rect));
            view->release();
            return rect;
        };
        const St::ViewRect wide = sizeOfNewView();
        KEEL_CHECK_EQ(wide.getWidth(), 500);
        KEEL_CHECK_EQ(wide.getHeight(), 200);
        // With nothing kept, the product's own default, and opening the view writes nothing.
        std::filesystem::remove(base::pathFromUtf8(file), ec);
        const St::ViewRect narrow = sizeOfNewView();
        KEEL_CHECK_EQ(narrow.getWidth(), 300);
        KEEL_CHECK_FALSE(std::filesystem::exists(base::pathFromUtf8(file), ec));
    }
    definition.createEditor = previous;
}

namespace {

/// The same two appearances, wide marked as the product's high-contrast one.
class ContrastEditor final : public ui::Editor {
public:
    using ui::Editor::Editor;
    void build() override {
        ui::Theme wide = ui::Theme::defaultDark();
        wide.setMetric(kBlockWidth, 500.0f);
        appearance().offer({{"narrow", "Narrow", ui::Theme::defaultDark()}, {.id = "wide", .name = "Wide", .theme = wide, .highContrast = true}});
        scene().root().emplace<ThemedBlock>();
    }
};

/// While it lives, the system's preferences are the test's, and the machine's are never read.
struct HeldPreferences {
    explicit HeldPreferences(bool highContrast) {
        ui::SystemPreferences preferences;
        preferences.highContrast = highContrast;
        ui::platform::setSystemPreferencesForTesting(preferences);
    }
    ~HeldPreferences() { ui::platform::setSystemPreferencesForTesting(std::nullopt); }
    HeldPreferences(const HeldPreferences&) = delete;
    HeldPreferences& operator=(const HeldPreferences&) = delete;
};

} // namespace

KEEL_TEST(vst3_view_opens_the_editor_in_high_contrast_while_the_system_asks) {
    // Windows' high contrast is read before the editor is sized (docs/VISUAL_SYSTEM.md §15): the
    // product's high-contrast appearance at its own size, or the one the person kept for those times.
    const OwnUserData userData;
    fv::Definition& definition = fv::definitionFor<examples::ReferenceChain>();
    const fv::EditorFactory previous = definition.createEditor;
    definition.createEditor = &ui::makeEditor<ContrastEditor>;
    {
        Rig rig(definition);
        KEEL_REQUIRE(rig.ok());
        KEEL_REQUIRE_EQ(rig.component->initialize(&rig.host), St::kResultOk);
        const auto widthOfNewView = [&rig] {
            St::IPlugView* view = rig.controller->createView(Vst::ViewType::kEditor);
            St::ViewRect rect;
            if (view == nullptr) {
                return 0;
            }
            St::IPlugViewContentScaleSupport* scaling = nullptr;
            if (view->queryInterface(St::IPlugViewContentScaleSupport::iid, reinterpret_cast<void**>(&scaling)) == St::kResultOk) {
                static_cast<void>(scaling->setContentScaleFactor(1.0f));
                scaling->release();
            }
            static_cast<void>(view->getSize(&rect));
            view->release();
            return rect.getWidth();
        };
        const processor::Spec& spec = rig.instance().spec();
        const std::string file =
            ui::interfacePreferencesFileFor(spec.vendor != nullptr ? spec.vendor : "", spec.name != nullptr ? spec.name : "");
        KEEL_REQUIRE(file.rfind(base::utf8FromPath(userData.path), 0) == 0); // the test's own folder
        {
            const HeldPreferences asked(true);
            KEEL_CHECK_EQ(widthOfNewView(), 500);
            // The person chose narrow for those times in an earlier session.
            const base::NonRealtime nrt;
            std::error_code ec;
            std::filesystem::create_directories(base::pathFromUtf8(file).parent_path(), ec);
            constexpr std::string_view kNarrow = "{\"appearanceHighContrast\": \"narrow\"}";
            KEEL_REQUIRE(base::writeFile(nrt, file.c_str(), std::as_bytes(std::span<const char>(kNarrow.data(), kNarrow.size()))).ok());
            KEEL_CHECK_EQ(widthOfNewView(), 300);
        }
        const HeldPreferences notAsked(false);
        KEEL_CHECK_EQ(widthOfNewView(), 300);
    }
    definition.createEditor = previous;
}

namespace {

/// The size the next ScreenEditor prefers, and how it resizes. A test sets both from the monitor it
/// runs on, so that the editor exactly fills that monitor wherever the test runs: Inside your Head's
/// 1280 x 800 on the owner's 1280 x 800-dip screen, whose bottom strip a host's title bar cut off
/// (2026-10-21).
ui::Size gScreenSize{1280.0f, 800.0f};
ui::Resizing gScreenResizing = ui::Resizing::Zoom;

/// The height of the red strip along the bottom of a FooteredBlock, in its own pixels.
constexpr float kFooter = 24.0f;

/// A dark body with a red strip along its bottom edge: the strip is what a person lost when the
/// editor was cut off, so the capture looks for it in the window's last rows.
class FooteredBlock final : public ui::Element {
public:
    ui::Size measure(const ui::BoxConstraints& constraints) override { return constraints.constrain(gScreenSize); }
    void paint(ui::Painter& painter) override {
        const ui::Rect box = localBounds();
        painter.fillRect(box, ui::Color(0.08f, 0.08f, 0.16f));
        painter.fillRect({0.0f, box.height - kFooter, box.width, kFooter}, ui::Color(1.0f, 0.0f, 0.0f));
    }
};

class ScreenEditor final : public ui::Editor {
public:
    using ui::Editor::Editor;
    void build() override {
        ui::SizePolicy policy;
        policy.resizing = gScreenResizing;
        policy.minimumZoom = 0.5f;
        policy.maximumZoom = 2.0f;
        policy.minimum = {gScreenSize.width * 0.5f, gScreenSize.height * 0.5f};
        setSizePolicy(policy);
        scene().root().emplace<FooteredBlock>();
    }
};

/// A window's client area as Windows composes it, captured even while the session is locked:
/// rows top first, four bytes a pixel, blue, green, red, alpha.
struct Capture {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> pixels;

    [[nodiscard]] bool ok() const noexcept { return !pixels.empty(); }
    [[nodiscard]] const std::uint8_t* at(int x, int y) const { return &pixels[(static_cast<std::size_t>(y) * width + x) * 4u]; }
    [[nodiscard]] bool red(int x, int y) const {
        const std::uint8_t* p = at(x, y);
        return p[2] > 200 && p[1] < 80 && p[0] < 80;
    }
    [[nodiscard]] bool body(int x, int y) const {
        const std::uint8_t* p = at(x, y);
        return p[2] < 80 && p[1] < 80 && p[0] < 100;
    }
};

[[nodiscard]] Capture captureClient(HWND window) {
    Capture shot;
    RECT client{};
    GetClientRect(window, &client);
    shot.width = client.right - client.left;
    shot.height = client.bottom - client.top;
    if (shot.width <= 0 || shot.height <= 0) {
        return shot;
    }
    HDC screen = GetDC(nullptr);
    HDC memory = CreateCompatibleDC(screen);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = shot.width;
    info.bmiHeader.biHeight = -shot.height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ previous = SelectObject(memory, bitmap);
    if (bits != nullptr && PrintWindow(window, memory, PW_CLIENTONLY | PW_RENDERFULLCONTENT) != FALSE) {
        GdiFlush();
        const auto* first = static_cast<const std::uint8_t*>(bits);
        shot.pixels.assign(first, first + static_cast<std::size_t>(shot.width) * static_cast<std::size_t>(shot.height) * 4u);
    }
    SelectObject(memory, previous);
    DeleteObject(bitmap);
    DeleteDC(memory);
    ReleaseDC(nullptr, screen);
    return shot;
}

/// Writes `shot` as a bitmap named `name` into the folder KEEL_TEST_CAPTURE_DIR names, when it names
/// one, so that a person or an agent can look at what the check saw. Nothing otherwise.
void keepCapture(const Capture& shot, const char* name) {
    const char* folder = std::getenv("KEEL_TEST_CAPTURE_DIR");
    if (folder == nullptr || !shot.ok()) {
        return;
    }
    const std::filesystem::path path = base::pathFromUtf8(folder) / name;
    FILE* out = nullptr;
    if (_wfopen_s(&out, path.c_str(), L"wb") != 0 || out == nullptr) {
        return;
    }
    BITMAPINFOHEADER header{};
    header.biSize = sizeof(header);
    header.biWidth = shot.width;
    header.biHeight = -shot.height;
    header.biPlanes = 1;
    header.biBitCount = 32;
    header.biCompression = BI_RGB;
    BITMAPFILEHEADER file{};
    file.bfType = 0x4D42; // "BM"
    file.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    file.bfSize = file.bfOffBits + static_cast<DWORD>(shot.pixels.size());
    std::fwrite(&file, sizeof(file), 1, out);
    std::fwrite(&header, sizeof(header), 1, out);
    std::fwrite(shot.pixels.data(), 1, shot.pixels.size(), out);
    std::fclose(out);
    std::printf("      kept %s\n", base::utf8FromPath(path).c_str());
}

} // namespace

// An editor with nothing recorded, as big as the screen it opens on, in a host's captioned frame
// sized from getSize as AdjustWindowRectExForDpi says, on the primary monitor in a per-monitor-aware
// thread. The frame must fit the monitor's work area, the editor must fill the frame's client area,
// and the last rows the window shows must be the editor's own bottom strip. Opening it records
// nothing, a host confirming the size records nothing, and a size the person chose opens as it was
// even when the monitor cannot hold it.
KEEL_TEST(vst3_view_an_editor_with_nothing_recorded_opens_within_its_monitor) {
    const DPI_AWARENESS_CONTEXT was = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    KEEL_REQUIRE(GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &monitor) != FALSE);
    const RECT work = monitor.rcWork;
    const LONG workWidth = work.right - work.left;
    const LONG workHeight = work.bottom - work.top;
    fv::Definition& definition = fv::definitionFor<examples::ReferenceChain>();
    const fv::EditorFactory previous = definition.createEditor;
    definition.createEditor = &ui::makeEditor<ScreenEditor>;
    for (const ui::Resizing resizing : {ui::Resizing::Zoom, ui::Resizing::Reflow}) {
        const bool zooms = resizing == ui::Resizing::Zoom;
        Rig rig(definition);
        KEEL_REQUIRE(rig.ok());
        KEEL_REQUIRE_EQ(rig.component->initialize(&rig.host), St::kResultOk);
        const HWND frameWindow = createHostFrame(work);
        KEEL_REQUIRE(frameWindow != nullptr);
        const UINT dpi = GetDpiForWindow(frameWindow);
        const float scale = static_cast<float>(dpi) / 96.0f;
        gScreenResizing = resizing;
        gScreenSize = {static_cast<float>(monitor.rcMonitor.right - monitor.rcMonitor.left) / scale,
                       static_cast<float>(monitor.rcMonitor.bottom - monitor.rcMonitor.top) / scale};

        // The host's order: the view, the scale of the window it will go in, the size, the frame.
        St::IPlugView* view = rig.controller->createView(Vst::ViewType::kEditor);
        KEEL_REQUIRE(view != nullptr);
        Frame frame;
        KEEL_CHECK_EQ(view->setFrame(&frame), St::kResultOk);
        St::IPlugViewContentScaleSupport* scaling = nullptr;
        KEEL_REQUIRE_EQ(view->queryInterface(St::IPlugViewContentScaleSupport::iid, reinterpret_cast<void**>(&scaling)), St::kResultOk);
        KEEL_CHECK_EQ(scaling->setContentScaleFactor(scale), St::kResultTrue);
        scaling->release();
        St::ViewRect rect;
        KEEL_REQUIRE_EQ(view->getSize(&rect), St::kResultOk);
        RECT outer{0, 0, rect.getWidth(), rect.getHeight()};
        AdjustWindowRectExForDpi(&outer, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
        std::printf("      %s: monitor %ld x %ld, work area %ld x %ld at %.2fx; getSize %d x %d, the frame %ld x %ld\n",
                    zooms ? "zoom" : "reflow", monitor.rcMonitor.right - monitor.rcMonitor.left,
                    monitor.rcMonitor.bottom - monitor.rcMonitor.top, workWidth, workHeight, static_cast<double>(scale),
                    rect.getWidth(), rect.getHeight(), outer.right - outer.left, outer.bottom - outer.top);
        // The frame Windows draws around it fits the work area, and the editor is no smaller than it
        // needs to be: it fills the room on at least one axis, within a pixel.
        KEEL_CHECK(outer.right - outer.left <= workWidth);
        KEEL_CHECK(outer.bottom - outer.top <= workHeight);
        const LONG roomWidth = workWidth - static_cast<LONG>(std::ceil(16.0f * scale - 1e-4f));
        const LONG roomHeight = workHeight - static_cast<LONG>(std::ceil(80.0f * scale - 1e-4f));
        KEEL_CHECK(rect.getWidth() <= roomWidth && rect.getHeight() <= roomHeight);
        KEEL_CHECK(rect.getWidth() >= roomWidth - 1 || rect.getHeight() >= roomHeight - 1);
        SetWindowPos(frameWindow, nullptr, work.left, work.top, outer.right - outer.left, outer.bottom - outer.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        ShowWindow(frameWindow, SW_SHOWNOACTIVATE);

        KEEL_REQUIRE_EQ(view->attached(frameWindow, St::kPlatformTypeHWND), St::kResultOk);
        const HWND child = GetWindow(frameWindow, GW_CHILD);
        KEEL_REQUIRE(child != nullptr);
        // Measured again on the frame's own monitor, which is the one the host was told about: no
        // second size to ask for. (Only certain with one monitor: before attached, the view guesses.)
        if (GetSystemMetrics(SM_CMONITORS) == 1) {
            KEEL_CHECK_EQ(frame.requests, 0);
        }
        St::ViewRect now;
        KEEL_REQUIRE_EQ(view->getSize(&now), St::kResultOk);
        KEEL_CHECK(now.getWidth() == rect.getWidth() && now.getHeight() == rect.getHeight());
        // What attached() alone made of it, before any host confirms a size: the editor fills the
        // frame's client area exactly, and its own bottom strip is the last thing the window shows -
        // drawn magnified for Zoom, laid out at the room for Reflow.
        static_cast<void>(runMessageLoop([] { return false; }, 0.4));
        RECT frameClient{};
        RECT childClient{};
        GetClientRect(frameWindow, &frameClient);
        GetClientRect(child, &childClient);
        std::printf("      the frame's client area %ld x %ld, the editor's window %ld x %ld\n", frameClient.right, frameClient.bottom,
                    childClient.right, childClient.bottom);
        KEEL_CHECK_EQ(childClient.right, static_cast<LONG>(now.getWidth()));
        KEEL_CHECK_EQ(childClient.bottom, static_cast<LONG>(now.getHeight()));
        // Equal, not merely inside: a window smaller than its frame is the uncovered strip. Until
        // 2026-11-11 this asked `<=`, which that defect passes.
        KEEL_CHECK(childClient.right == frameClient.right && childClient.bottom == frameClient.bottom);
        const Capture shot = captureClient(child);
        KEEL_REQUIRE(shot.ok());
        keepCapture(shot, zooms ? "vst3-fit-zoom.bmp" : "vst3-fit-reflow.bmp");
        // Device pixels per pixel of the scene: the scale times the zoom, or the scale alone.
        const float shown = zooms ? static_cast<float>(now.getWidth()) / gScreenSize.width : scale;
        const int strip = static_cast<int>(std::lround(kFooter * shown));
        const int middle = shot.width / 2;
        std::printf("      %d x %d captured; the strip is %d rows\n", shot.width, shot.height, strip);
        KEEL_CHECK(shot.red(middle, shot.height - 1));
        KEEL_CHECK(shot.red(4, shot.height - strip / 2));
        KEEL_CHECK(shot.red(shot.width - 5, shot.height - strip / 2));
        KEEL_CHECK(shot.body(middle, shot.height - strip - 3));
        KEEL_CHECK(shot.body(middle, shot.height / 2));

        // A host confirming the size, as hosts do after attached, chooses nothing.
        St::ViewRect same = now;
        KEEL_CHECK_EQ(view->onSize(&same), St::kResultOk);
        KEEL_CHECK_EQ(rig.instance().editorState().width, 0.0f);
        KEEL_CHECK_EQ(rig.instance().editorState().height, 0.0f);

        KEEL_CHECK_EQ(view->removed(), St::kResultOk);
        KEEL_CHECK_EQ(view->release(), 0u);

        // A size the person chose - the whole preferred size - opens as it was, room or not.
        rig.instance().setEditorState({gScreenSize.width, gScreenSize.height, 1.0f});
        St::IPlugView* chosen = rig.controller->createView(Vst::ViewType::kEditor);
        KEEL_REQUIRE(chosen != nullptr);
        KEEL_REQUIRE_EQ(chosen->queryInterface(St::IPlugViewContentScaleSupport::iid, reinterpret_cast<void**>(&scaling)), St::kResultOk);
        KEEL_CHECK_EQ(scaling->setContentScaleFactor(scale), St::kResultTrue);
        scaling->release();
        KEEL_REQUIRE_EQ(chosen->getSize(&rect), St::kResultOk);
        KEEL_CHECK_EQ(rect.getWidth(), static_cast<St::int32>(monitor.rcMonitor.right - monitor.rcMonitor.left));
        KEEL_CHECK_EQ(rect.getHeight(), static_cast<St::int32>(monitor.rcMonitor.bottom - monitor.rcMonitor.top));
        KEEL_CHECK_EQ(chosen->release(), 0u);
        DestroyWindow(frameWindow);
    }
    definition.createEditor = previous;
    SetThreadDpiAwarenessContext(was);
}

// ---- the view and the host's frame (docs/adr/0047-resizable-editors.md, "The host's allocation") ------
//
// The contract, from the uncovered strips measured on 2026-10-29 in Inside your Head, Matter Resonator
// and the Electronic Bass Synth Machine (Codex's Reusable Component Library,
// docs/PLUGIN_WINDOW_SIZING.md): whatever the host allocates, the editor's window has exactly those
// device pixels, getSize says so, the scene is painted across them and the pointer lands where it
// looks. Each frame here is sized BEFORE attached() and no test repairs it afterwards: a fixture that
// did hid the opening gap from the first repair of that incident.

namespace {

constexpr float kCoverWidth = 400.0f;
constexpr float kCoverHeight = 260.0f;

/// How the next CoverEditor resizes.
ui::Resizing gCoverResizing = ui::Resizing::Zoom;
/// The polls the editor has had: one for each tick of its window.
int gCoverPolls = 0;
/// Where the last press landed in the block, in its own coordinates; negative until one does.
ui::Point gCoverPress{-1.0f, -1.0f};

/// 400 x 260 device-independent pixels that zoom 0.5 to 1.5, reflow between 200 x 130 and 600 x 390,
/// or stay as they are.
[[nodiscard]] ui::SizePolicy coverPolicy(ui::Resizing resizing) {
    ui::SizePolicy policy;
    policy.resizing = resizing;
    policy.minimumZoom = 0.5f;
    policy.maximumZoom = 1.5f;
    policy.minimum = {kCoverWidth * 0.5f, kCoverHeight * 0.5f};
    policy.maximum = {kCoverWidth * 1.5f, kCoverHeight * 1.5f};
    return policy;
}

/// A dark body with a red strip along its bottom edge, which records where it is pressed.
class CoverBlock final : public ui::Element {
public:
    ui::Size measure(const ui::BoxConstraints& constraints) override { return constraints.constrain({kCoverWidth, kCoverHeight}); }
    void paint(ui::Painter& painter) override {
        const ui::Rect box = localBounds();
        painter.fillRect(box, ui::Color(0.08f, 0.08f, 0.16f));
        painter.fillRect({0.0f, box.height - kFooter, box.width, kFooter}, ui::Color(1.0f, 0.0f, 0.0f));
    }
    bool onPointer(const ui::PointerEvent& event) override {
        if (event.kind == ui::PointerKind::Down) {
            gCoverPress = event.position;
        }
        return true;
    }
};

class CoverEditor final : public ui::Editor {
public:
    using ui::Editor::Editor;
    void build() override {
        setSizePolicy(coverPolicy(gCoverResizing));
        scene().root().emplace<CoverBlock>();
    }
    void onPoll() override { ++gCoverPolls; }
};

/// A view with a CoverEditor and a host around it, made in the host's order: the view, the scale of
/// the frame it will go in, the size. attach() then makes the frame and only after that attaches.
struct CoverHost {
    Rig rig;
    Frame frame;
    HWND window = nullptr;
    St::IPlugView* view = nullptr;
    float scale = 1.0f;
    St::ViewRect announced{0, 0, 0, 0};
    ui::EditorSizing sizing;
    bool made = false;

    CoverHost(fv::Definition& definition, ui::Resizing resizing, bool withFrame = true)
        : rig(definition), sizing(coverPolicy(resizing), {kCoverWidth, kCoverHeight}) {
        gCoverResizing = resizing;
        gCoverPolls = 0;
        gCoverPress = {-1.0f, -1.0f};
        if (!rig.ok() || rig.component->initialize(&rig.host) != St::kResultOk) {
            return;
        }
        window = createHostFrame();
        if (window == nullptr) {
            return;
        }
        scale = static_cast<float>(GetDpiForWindow(window)) / 96.0f;
        view = rig.controller->createView(Vst::ViewType::kEditor);
        if (view == nullptr) {
            return;
        }
        if (withFrame) {
            frame.window = window;
            static_cast<void>(view->setFrame(&frame));
        }
        St::IPlugViewContentScaleSupport* scaling = nullptr;
        if (view->queryInterface(St::IPlugViewContentScaleSupport::iid, reinterpret_cast<void**>(&scaling)) != St::kResultOk) {
            return;
        }
        static_cast<void>(scaling->setContentScaleFactor(scale));
        scaling->release();
        made = view->getSize(&announced) == St::kResultOk;
    }
    ~CoverHost() {
        if (view != nullptr) {
            static_cast<void>(view->removed());
            view->release();
        }
        if (window != nullptr) {
            DestroyWindow(window);
        }
    }
    CoverHost(const CoverHost&) = delete;
    CoverHost& operator=(const CoverHost&) = delete;

    /// `dips` device-independent pixels in device pixels at the frame's scale.
    [[nodiscard]] LONG px(float dips) const { return std::lround(dips * scale); }
    /// The size the editor's policy holds `pixels` to.
    [[nodiscard]] Pixels fitted(Pixels pixels) const {
        const ui::PixelSize fit = sizing.fit({static_cast<std::uint32_t>(pixels.width), static_cast<std::uint32_t>(pixels.height)}, scale);
        return {static_cast<LONG>(fit.width), static_cast<LONG>(fit.height)};
    }
    /// The host's order: its frame at `pixels`, and only then attached().
    [[nodiscard]] bool attach(Pixels pixels) {
        return allocate(window, pixels.width, pixels.height) && view->attached(window, St::kPlatformTypeHWND) == St::kResultOk;
    }
    [[nodiscard]] HWND child() const { return GetWindow(window, GW_CHILD); }
    [[nodiscard]] Pixels reported() const {
        St::ViewRect rect;
        static_cast<void>(view->getSize(&rect));
        return {rect.getWidth(), rect.getHeight()};
    }
    /// The frame's client area, the editor's window and getSize are one size: `size`.
    [[nodiscard]] bool coherentAt(Pixels size) const {
        return child() != nullptr && clientOf(window) == size && clientOf(child()) == size && reported() == size;
    }
    /// The host resizes its frame and tells the view, in IPlugView's order.
    [[nodiscard]] St::tresult send(Pixels pixels) {
        static_cast<void>(allocate(window, pixels.width, pixels.height));
        St::ViewRect rect(0, 0, pixels.width, pixels.height);
        return view->onSize(&rect);
    }
    /// Runs the host's message loop until the editor's window has ticked `ticks` more times: a bound
    /// no scheduler delay reaches, so that a loaded machine is slow here and never wrong.
    [[nodiscard]] bool tick(int ticks = 3) const {
        const int until = gCoverPolls + ticks;
        static_cast<void>(runMessageLoop([&] { return gCoverPolls >= until; }, 60.0));
        return gCoverPolls >= until;
    }
    /// Runs the message loop until `done`, as tick() does.
    [[nodiscard]] bool until(const std::function<bool()>& done) const {
        static_cast<void>(runMessageLoop(done, 60.0));
        return done();
    }
};

/// definitionFor<ReferenceChain> with a CoverEditor while it lives.
struct CoverDefinition {
    fv::Definition& definition = fv::definitionFor<examples::ReferenceChain>();
    fv::EditorFactory previous = definition.createEditor;
    CoverDefinition() { definition.createEditor = &ui::makeEditor<CoverEditor>; }
    ~CoverDefinition() { definition.createEditor = previous; }
    CoverDefinition(const CoverDefinition&) = delete;
    CoverDefinition& operator=(const CoverDefinition&) = delete;
};

[[nodiscard]] const char* nameOf(ui::Resizing resizing) {
    return resizing == ui::Resizing::Zoom ? "zoom" : resizing == ui::Resizing::Reflow ? "reflow" : "fixed";
}

} // namespace

// The frame is there before the view is attached, at a size the host chose, and the host never calls
// onSize. A remembered frame, a frame from another version's proportions, a frame below the smallest
// size: the window covers each, and a host that listens is asked once for the size the policy allows.
KEEL_TEST(vst3_view_covers_the_frame_the_host_made_before_it_attached) {
    const PerMonitorThread aware;
    const CoverDefinition editor;
    struct Shape {
        const char* what;
        float width; ///< device-independent pixels; zero takes what getSize gave
        float height;
    };
    const Shape shapes[] = {{"the size getSize gave", 0.0f, 0.0f},      {"another size the policy allows", 500.0f, 325.0f},
                            {"wider than the policy allows", 640.0f, 260.0f}, {"taller than the policy allows", 400.0f, 420.0f},
                            {"below the smallest size", 180.0f, 117.0f},      {"above the largest size", 700.0f, 455.0f}};
    enum class Host { Follows, Refuses, HasNoFrame };
    int views = 0;
    for (const ui::Resizing resizing : {ui::Resizing::Zoom, ui::Resizing::Reflow, ui::Resizing::Fixed}) {
        for (const Shape& shape : shapes) {
            for (const Host kind : {Host::Follows, Host::Refuses, Host::HasNoFrame}) {
                if (kind == Host::HasNoFrame && shape.width != 640.0f) {
                    continue; // one shape is enough for a host with no IPlugFrame
                }
                if (resizing == ui::Resizing::Fixed && shape.width != 0.0f && shape.width != 640.0f) {
                    continue; // a fixed editor allows one size: its own, and one other shape, say it all
                }
                CoverHost host(editor.definition, resizing, kind != Host::HasNoFrame);
                KEEL_REQUIRE(host.made);
                host.frame.accept = kind == Host::Follows;
                const Pixels made = shape.width == 0.0f ? Pixels{host.announced.getWidth(), host.announced.getHeight()}
                                                        : Pixels{host.px(shape.width), host.px(shape.height)};
                const Pixels allowed = host.fitted(made);
                const bool fits = allowed == made;
                KEEL_CHECK(fits == (shape.width == 0.0f || (resizing != ui::Resizing::Fixed && shape.width == 500.0f)));
                KEEL_REQUIRE(host.attach(made));
                ++views;
                // What attached() alone made of it, with nothing pumped and no onSize from the host.
                const Pixels expected = !fits && kind == Host::Follows ? allowed : made;
                const int asked = fits || kind == Host::HasNoFrame ? 0 : 1;
                const bool coherent = host.coherentAt(expected);
                KEEL_CHECK(coherent);
                KEEL_CHECK_EQ(host.frame.requests, asked);
                if (asked == 1) {
                    KEEL_CHECK(host.frame.last.getWidth() == allowed.width && host.frame.last.getHeight() == allowed.height);
                }
                // Nothing drifts, and a host that refused is not asked again, tick after tick.
                KEEL_CHECK(host.tick(4));
                KEEL_CHECK(host.coherentAt(expected));
                KEEL_CHECK_EQ(host.frame.requests, asked);
                // Opening is nobody's choice: nothing is recorded for the project.
                KEEL_CHECK_EQ(host.rig.instance().editorState().width, 0.0f);
                if (!coherent) {
                    const Pixels frame = clientOf(host.window);
                    const Pixels child = host.child() != nullptr ? clientOf(host.child()) : Pixels{};
                    const Pixels said = host.reported();
                    std::printf("      %s, %s, host %d: frame %ld x %ld, window %ld x %ld, getSize %ld x %ld, expected %ld x %ld\n",
                                nameOf(resizing), shape.what, static_cast<int>(kind), frame.width, frame.height, child.width,
                                child.height, said.width, said.height, expected.width, expected.height);
                }
            }
        }
    }
    std::printf("      %d views opened in frames made first, at %u dpi\n", views, GetDpiForSystem());
}

// A host that sizes its frame and never says so: the editor's window follows on its next tick. The
// frame alone, the window alone, and both.
KEEL_TEST(vst3_view_follows_a_frame_the_host_resizes_without_a_word) {
    const PerMonitorThread aware;
    const CoverDefinition editor;
    for (const ui::Resizing resizing : {ui::Resizing::Zoom, ui::Resizing::Reflow}) {
        CoverHost host(editor.definition, resizing);
        KEEL_REQUIRE(host.made);
        const Pixels opened{host.announced.getWidth(), host.announced.getHeight()};
        KEEL_REQUIRE(host.attach(opened));
        KEEL_CHECK(host.tick());
        KEEL_CHECK(host.coherentAt(opened));
        const auto state = [&]() -> processor::Instance::EditorState { return host.rig.instance().editorState(); };
        KEEL_CHECK_EQ(state().width, 0.0f);

        // The frame alone, to a size the policy allows: somebody dragged it, which is a choice.
        const Pixels dragged{host.px(500.0f), host.px(325.0f)};
        KEEL_REQUIRE(allocate(host.window, dragged.width, dragged.height));
        KEEL_CHECK(host.until([&] { return host.coherentAt(dragged); }));
        KEEL_CHECK_EQ(host.frame.requests, 0);
        if (resizing == ui::Resizing::Zoom) {
            KEEL_CHECK_NEAR(state().zoom, 1.25f, 0.01f);
        } else {
            KEEL_CHECK_NEAR(state().width, 500.0f, 1.0f);
            KEEL_CHECK_NEAR(state().height, 325.0f, 1.0f);
        }

        // The window alone: it goes back to its frame.
        SetWindowPos(host.child(), nullptr, 0, 0, host.px(300.0f), host.px(200.0f), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        KEEL_CHECK(clientOf(host.child()) == (Pixels{host.px(300.0f), host.px(200.0f)}));
        KEEL_CHECK(host.until([&] { return host.coherentAt(dragged); }));

        // Both at once.
        const Pixels both{host.px(440.0f), host.px(286.0f)};
        KEEL_REQUIRE(allocate(host.window, both.width, both.height));
        SetWindowPos(host.child(), nullptr, 0, 0, host.px(300.0f), host.px(200.0f), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        KEEL_CHECK(host.until([&] { return host.coherentAt(both); }));
        KEEL_CHECK_EQ(host.frame.requests, 0);

        // The frame alone, to a size the policy would change: the host is asked for the allowed one,
        // resizes itself and says so.
        const Pixels wide{host.px(640.0f), host.px(260.0f)};
        const Pixels allowed = host.fitted(wide);
        KEEL_CHECK(!(allowed == wide));
        KEEL_REQUIRE(allocate(host.window, wide.width, wide.height));
        KEEL_CHECK(host.until([&] { return host.frame.requests == 1 && host.coherentAt(allowed); }));
        KEEL_CHECK(host.frame.last.getWidth() == allowed.width && host.frame.last.getHeight() == allowed.height);

        // A host that refuses: the window covers the frame as it is, and the host is asked once.
        host.frame.accept = false;
        const Pixels large{host.px(700.0f), host.px(455.0f)};
        KEEL_REQUIRE(allocate(host.window, large.width, large.height));
        KEEL_CHECK(host.until([&] { return host.frame.requests == 2 && host.coherentAt(large); }));
        KEEL_CHECK(host.tick(5));
        KEEL_CHECK(host.coherentAt(large));
        KEEL_CHECK_EQ(host.frame.requests, 2);

        // An allowed frame in between, and the same refused one is asked about again: the count of
        // requests is restored, so a later mistake of the host's is not met with silence.
        KEEL_REQUIRE(allocate(host.window, dragged.width, dragged.height));
        KEEL_CHECK(host.until([&] { return host.coherentAt(dragged); }));
        KEEL_REQUIRE(allocate(host.window, large.width, large.height));
        KEEL_CHECK(host.until([&] { return host.frame.requests == 3 && host.coherentAt(large); }));
        std::printf("      %s: the frame followed through %d ticks\n", nameOf(resizing), gCoverPolls);
    }
}

// onSize: the window takes exactly the size it is told, the host is asked for the size the policy
// allows, and a rectangle no window can have changes nothing.
KEEL_TEST(vst3_view_takes_the_size_onsize_gives_and_asks_for_the_one_it_allows) {
    const PerMonitorThread aware;
    const CoverDefinition editor;
    for (const ui::Resizing resizing : {ui::Resizing::Zoom, ui::Resizing::Reflow}) {
        CoverHost host(editor.definition, resizing);
        KEEL_REQUIRE(host.made);
        const Pixels opened{host.announced.getWidth(), host.announced.getHeight()};
        KEEL_REQUIRE(host.attach(opened));
        const auto state = [&]() -> processor::Instance::EditorState { return host.rig.instance().editorState(); };
        const auto recorded = [&](Pixels pixels) {
            // What the state holds stands for `pixels`: the zoom, or the layout.
            return resizing == ui::Resizing::Zoom
                       ? std::abs(state().zoom - static_cast<float>(pixels.width) / (kCoverWidth * host.scale)) < 0.01f
                       : std::abs(state().width - static_cast<float>(pixels.width) / host.scale) < 1.0f &&
                             std::abs(state().height - static_cast<float>(pixels.height) / host.scale) < 1.0f;
        };

        // A size the policy allows: taken, and recorded as the choice it is.
        const Pixels dragged{host.px(500.0f), host.px(325.0f)};
        KEEL_CHECK_EQ(host.send(dragged), St::kResultOk);
        KEEL_CHECK(host.coherentAt(dragged));
        KEEL_CHECK_EQ(host.frame.requests, 0);
        KEEL_CHECK(recorded(dragged));

        // A size the policy would change, from a host that follows: it is asked inside onSize for the
        // allowed one, takes it, and what is recorded is that.
        const Pixels wide{host.px(640.0f), host.px(260.0f)};
        const Pixels allowedWide = host.fitted(wide);
        KEEL_CHECK_EQ(host.send(wide), St::kResultOk);
        KEEL_CHECK_EQ(host.frame.requests, 1);
        KEEL_CHECK(host.frame.last.getWidth() == allowedWide.width && host.frame.last.getHeight() == allowedWide.height);
        KEEL_CHECK(host.coherentAt(allowedWide));
        KEEL_CHECK(recorded(allowedWide));

        // The same from a host that refuses: the window still takes exactly what it was told, so it
        // covers the frame; the host is asked once, not again for the same rectangle, and not on ticks.
        host.frame.accept = false;
        const Pixels tall{host.px(400.0f), host.px(420.0f)};
        const Pixels allowedTall = host.fitted(tall);
        KEEL_CHECK(!(allowedTall == tall));
        KEEL_CHECK_EQ(host.send(tall), St::kResultOk);
        KEEL_CHECK(host.coherentAt(tall));
        KEEL_CHECK_EQ(host.frame.requests, 2);
        KEEL_CHECK(recorded(allowedTall)); // the allowed size nearest the choice, never the rectangle itself
        KEEL_CHECK_EQ(host.send(tall), St::kResultOk);
        KEEL_CHECK(host.tick(4));
        KEEL_CHECK(host.coherentAt(tall));
        KEEL_CHECK_EQ(host.frame.requests, 2);

        // A host that grants another size than it was asked for: the window is what the host made.
        host.frame.accept = true;
        const Pixels granted{host.px(440.0f), host.px(286.0f)};
        host.frame.grant = St::ViewRect(0, 0, granted.width, granted.height);
        KEEL_CHECK_EQ(host.send(wide), St::kResultOk);
        KEEL_CHECK_EQ(host.frame.requests, 3);
        KEEL_CHECK(host.coherentAt(granted));
        // And one that grants it without calling onSize: the frame is read instead.
        host.frame.callOnSize = false;
        KEEL_CHECK_EQ(host.send(tall), St::kResultOk);
        KEEL_CHECK_EQ(host.frame.requests, 4);
        KEEL_CHECK(host.coherentAt(granted));
        host.frame.callOnSize = true;
        host.frame.grant = St::ViewRect(0, 0, 0, 0);

        // A host that answers a request by sending yet another size the policy would change, from
        // inside the request: no request is made from inside one, so there is no loop to start.
        int nested = -1;
        const Pixels large{host.px(700.0f), host.px(455.0f)};
        host.frame.inside = [&](St::IPlugView* inner) {
            if (nested < 0) {
                const int before = host.frame.requests;
                St::ViewRect again(0, 0, large.width, large.height);
                static_cast<void>(inner->onSize(&again));
                nested = host.frame.requests - before;
            }
        };
        KEEL_CHECK_EQ(host.send(wide), St::kResultOk);
        KEEL_CHECK_EQ(nested, 0);
        host.frame.inside = nullptr;
        KEEL_CHECK(host.until([&] { return host.coherentAt(clientOf(host.window)); }));

        // Rectangles no window can have: refused, and nothing moves - not the window, not what
        // getSize says, not the project's state, and the host is not asked anything.
        KEEL_CHECK_EQ(host.send(dragged), St::kResultOk);
        KEEL_CHECK(host.coherentAt(dragged));
        const int requests = host.frame.requests;
        const processor::Instance::EditorState before = state();
        const St::int32 most = std::numeric_limits<St::int32>::max();
        const St::int32 least = std::numeric_limits<St::int32>::min();
        St::ViewRect impossible[] = {St::ViewRect(0, 0, 0, 0),      St::ViewRect(0, 0, 0, 300),   St::ViewRect(0, 0, 300, 0),
                                     St::ViewRect(0, 0, -400, 300), St::ViewRect(500, 0, 100, 300), St::ViewRect(0, 0, 16385, 300),
                                     St::ViewRect(0, 0, 300, 20000), St::ViewRect(least, 0, most, 300), St::ViewRect(0, least, 300, most)};
        for (St::ViewRect& rect : impossible) {
            KEEL_CHECK_EQ(host.view->onSize(&rect), St::kInvalidArgument);
            KEEL_CHECK(host.coherentAt(dragged));
        }
        KEEL_CHECK_EQ(host.view->onSize(nullptr), St::kInvalidArgument);
        KEEL_CHECK_EQ(host.frame.requests, requests);
        KEEL_CHECK(state().width == before.width && state().height == before.height && state().zoom == before.zoom);
        // The constraint answers for the same extremes without overflowing.
        St::ViewRect extreme(least, least, most, most);
        KEEL_CHECK_EQ(host.view->checkSizeConstraint(&extreme), St::kResultOk);
        KEEL_CHECK(extreme.right > extreme.left && extreme.bottom > extreme.top);

        // A host that answers every request by taking yet another size the policy would change: it
        // is asked a bounded number of times in a row, and the window covers its frame throughout.
        const int asked = host.frame.requests;
        int turn = 0;
        host.frame.callOnSize = false;
        host.frame.inside = [&](St::IPlugView*) {
            const Pixels next = (++turn % 2) != 0 ? large : wide;
            host.frame.grant = St::ViewRect(0, 0, next.width, next.height);
        };
        KEEL_CHECK_EQ(host.send(tall), St::kResultOk);
        KEEL_CHECK(host.tick(12));
        std::printf("      %s: a host that never settles was asked %d times\n", nameOf(resizing), host.frame.requests - asked);
        KEEL_CHECK(host.frame.requests - asked >= 1 && host.frame.requests - asked <= 4);
        KEEL_CHECK(host.coherentAt(clientOf(host.window)));
    }
}

// A host that takes the view away from inside a request the view made: from onSize, which the host
// itself called, and from a tick, where the editor's own window is the caller and must outlive the
// call. The view attaches again afterwards, and is let go with nothing left holding it.
KEEL_TEST(vst3_view_survives_a_host_that_removes_it_inside_a_resize_request) {
    const PerMonitorThread aware;
    const CoverDefinition editor;
    for (const bool fromTick : {false, true}) {
        CoverHost host(editor.definition, ui::Resizing::Zoom);
        KEEL_REQUIRE(host.made);
        const Pixels opened{host.announced.getWidth(), host.announced.getHeight()};
        KEEL_REQUIRE(host.attach(opened));
        KEEL_CHECK(host.tick());
        int removals = 0;
        host.frame.inside = [&](St::IPlugView* inner) {
            ++removals;
            static_cast<void>(inner->removed());
        };
        const Pixels wide{host.px(640.0f), host.px(260.0f)};
        if (fromTick) {
            KEEL_REQUIRE(allocate(host.window, wide.width, wide.height));
            KEEL_CHECK(host.until([&] { return removals == 1; }));
        } else {
            static_cast<void>(host.send(wide));
        }
        KEEL_CHECK_EQ(removals, 1);
        // The request's own code has returned by now: the window is gone and nothing ticks.
        static_cast<void>(runMessageLoop([] { return false; }, 0.1));
        KEEL_CHECK(host.child() == nullptr);
        const int polls = gCoverPolls;
        static_cast<void>(runMessageLoop([] { return false; }, 0.1));
        KEEL_CHECK_EQ(gCoverPolls, polls);
        // And the view attaches again, into a frame of yet another size, which it covers.
        host.frame.inside = nullptr;
        host.frame.accept = false;
        KEEL_REQUIRE(host.attach(wide));
        KEEL_CHECK(host.coherentAt(wide));
        KEEL_CHECK(host.tick());
        KEEL_CHECK(host.coherentAt(wide));
        KEEL_CHECK_EQ(host.view->removed(), St::kResultOk);
        KEEL_CHECK_EQ(host.view->release(), 0u);
        host.view = nullptr;
        std::printf("      removed from inside %s: reattached and released\n", fromTick ? "a tick" : "onSize");
    }
}

// The same frame twice is one frame: setting it again must not let go of it first.
KEEL_TEST(vst3_view_keeps_a_frame_set_twice) {
    const PerMonitorThread aware;
    const CoverDefinition editor;
    CoverHost host(editor.definition, ui::Resizing::Zoom);
    KEEL_REQUIRE(host.made);
    // The view's reference is the only one, as with a host that hands its frame over.
    host.frame.refs = 1;
    host.frame.fewest = ~0u;
    KEEL_CHECK_EQ(host.view->setFrame(&host.frame), St::kResultOk);
    KEEL_CHECK_EQ(host.view->setFrame(&host.frame), St::kResultOk);
    KEEL_CHECK_EQ(host.frame.refs, 1u);
    KEEL_CHECK(host.frame.fewest >= 1u); // never without a reference in between
    const Pixels wide{host.px(640.0f), host.px(260.0f)};
    KEEL_REQUIRE(host.attach(wide));
    KEEL_CHECK_EQ(host.frame.requests, 1); // still the frame it asks
    KEEL_CHECK(host.coherentAt(host.fitted(wide)));
    KEEL_CHECK_EQ(host.view->setFrame(nullptr), St::kResultOk);
    KEEL_CHECK_EQ(host.view->setFrame(nullptr), St::kResultOk);
}

// What a person sees and touches when the host keeps a frame the policy would change: the editor is
// painted across the whole frame - its layout magnified by the smaller axis, the rest in the theme's
// background, nothing left to the host's white - and a press lands on the control under it.
KEEL_TEST(vst3_view_paints_and_hears_the_pointer_across_a_frame_its_policy_would_change) {
    const PerMonitorThread aware;
    const CoverDefinition editor;
    CoverHost host(editor.definition, ui::Resizing::Zoom);
    KEEL_REQUIRE(host.made);
    host.frame.accept = false; // the host keeps its frame
    const Pixels wide{host.px(640.0f), host.px(260.0f)};
    KEEL_REQUIRE(allocate(host.window, wide.width, wide.height));
    ShowWindow(host.window, SW_SHOWNOACTIVATE);
    KEEL_REQUIRE_EQ(host.view->attached(host.window, St::kPlatformTypeHWND), St::kResultOk);
    KEEL_CHECK(host.tick(6));
    KEEL_CHECK(host.coherentAt(wide));
    const auto press = [&](float x, float y) {
        gCoverPress = {-1.0f, -1.0f};
        const LPARAM at = MAKELPARAM(host.px(x), host.px(y));
        SendMessageW(host.child(), WM_LBUTTONDOWN, MK_LBUTTON, at);
        SendMessageW(host.child(), WM_LBUTTONUP, 0, at);
        return gCoverPress;
    };
    {
        const Capture shot = captureClient(host.child());
        KEEL_REQUIRE(shot.ok());
        keepCapture(shot, "vst3-cover-wide.bmp");
        KEEL_CHECK(shot.width == wide.width && shot.height == wide.height);
        // The layout fills the height at zoom 1, so it is 400 dips wide; the last 240 are margin.
        const int content = static_cast<int>(host.px(kCoverWidth));
        const int strip = static_cast<int>(host.px(kFooter));
        KEEL_CHECK(shot.red(4, shot.height - strip / 2));
        KEEL_CHECK(shot.red(content - 5, shot.height - strip / 2));
        KEEL_CHECK(shot.body(content / 2, shot.height / 2));
        KEEL_CHECK(!shot.red(content + 5, shot.height - strip / 2));
        const std::uint8_t* margin = shot.at(shot.width - 5, shot.height / 2);
        const bool white = margin[0] > 240 && margin[1] > 240 && margin[2] > 240;
        std::printf("      %d x %d captured; the margin is %u %u %u\n", shot.width, shot.height, static_cast<unsigned>(margin[2]),
                    static_cast<unsigned>(margin[1]), static_cast<unsigned>(margin[0]));
        KEEL_CHECK(!white);
        // A press on the layout lands where it looks; one on the margin lands on nothing.
        const ui::Point on = press(100.0f, 50.0f);
        KEEL_CHECK_NEAR(on.x, 100.0f, 1.0f);
        KEEL_CHECK_NEAR(on.y, 50.0f, 1.0f);
        const ui::Point off = press(520.0f, 50.0f);
        KEEL_CHECK(off.x < 0.0f);
    }
    {
        // A size the policy allows, magnified 1.25: the strip runs the whole width, and a press at
        // the middle of the window is the middle of the layout.
        const Pixels zoomed{host.px(500.0f), host.px(325.0f)};
        KEEL_CHECK_EQ(host.send(zoomed), St::kResultOk);
        KEEL_CHECK(host.tick(6));
        KEEL_CHECK(host.coherentAt(zoomed));
        const Capture shot = captureClient(host.child());
        KEEL_REQUIRE(shot.ok());
        keepCapture(shot, "vst3-cover-zoomed.bmp");
        KEEL_CHECK(shot.width == zoomed.width && shot.height == zoomed.height);
        const int strip = static_cast<int>(std::lround(kFooter * 1.25f * host.scale));
        KEEL_CHECK(shot.red(4, shot.height - strip / 2));
        KEEL_CHECK(shot.red(shot.width - 5, shot.height - strip / 2));
        KEEL_CHECK(shot.body(shot.width / 2, shot.height / 2));
        const ui::Point middle = press(250.0f, 162.5f);
        KEEL_CHECK_NEAR(middle.x, 200.0f, 1.0f);
        KEEL_CHECK_NEAR(middle.y, 130.0f, 1.0f);
    }
}
#endif

// ---- the program list over the factory presets (docs/PRESETS.md §3) ------------------------------------
#include <keel/examples/poly_synth.hpp>

KEEL_TEST(vst3_program_list_exposes_the_factory_presets_and_a_program_change_parameter) {
    Rig rig(fv::definitionFor<examples::PolySynth>());
    KEEL_REQUIRE(rig.ok());
    KEEL_REQUIRE(rig.start(48000.0, 64));

    Vst::IUnitInfo* units = nullptr;
    KEEL_REQUIRE_EQ(rig.object->queryInterface(Vst::IUnitInfo::iid, reinterpret_cast<void**>(&units)), St::kResultOk);
    KEEL_CHECK_EQ(units->getProgramListCount(), 1);
    Vst::ProgramListInfo list{};
    KEEL_REQUIRE_EQ(units->getProgramListInfo(0, list), St::kResultOk);
    KEEL_CHECK_EQ(list.programCount, 3);
    KEEL_CHECK(ascii(list.name) == "Factory presets");
    Vst::UnitInfo unit{};
    KEEL_REQUIRE_EQ(units->getUnitInfo(0, unit), St::kResultOk);
    KEEL_CHECK_EQ(unit.programListId, list.id);
    Vst::String128 name{};
    KEEL_REQUIRE_EQ(units->getProgramName(list.id, 1, name), St::kResultOk);
    KEEL_CHECK(ascii(name) == "Pad");
    KEEL_CHECK_EQ(units->getProgramName(list.id, 3, name), St::kResultFalse);
    KEEL_CHECK_EQ(units->getProgramName(list.id + 1, 0, name), St::kResultFalse);
    units->release();

    // The program-change parameter comes last: a list of the presets, automatable.
    const St::int32 count = rig.controller->getParameterCount();
    Vst::ParameterInfo info{};
    KEEL_REQUIRE_EQ(rig.controller->getParameterInfo(count - 1, info), St::kResultOk);
    KEEL_CHECK((info.flags & Vst::ParameterInfo::kIsProgramChange) != 0);
    KEEL_CHECK((info.flags & Vst::ParameterInfo::kIsList) != 0);
    KEEL_CHECK_EQ(info.stepCount, 2);
    KEEL_CHECK(ascii(info.title) == "Preset");
    Vst::String128 text{};
    KEEL_REQUIRE_EQ(rig.controller->getParamStringByValue(info.id, 1.0, text), St::kResultOk);
    KEEL_CHECK(ascii(text) == "Pluck");
    KEEL_REQUIRE_EQ(rig.controller->getParamStringByValue(info.id, 0.5, text), St::kResultOk);
    KEEL_CHECK(ascii(text) == "Pad");

    // Selecting a program loads the preset: Pluck has no sustain (table index 9), Pad three unison voices.
    const Vst::ParamID sustainId = rig.paramId(9);
    const Vst::ParamID unisonId = rig.paramId(1);
    KEEL_CHECK(rig.controller->getParamNormalized(sustainId) > 0.5); // the default 0.7
    const int restartsBefore = rig.handler.restarts;
    KEEL_REQUIRE_EQ(rig.controller->setParamNormalized(info.id, 1.0), St::kResultOk);
    KEEL_CHECK_NEAR(rig.controller->getParamNormalized(info.id), 1.0, 1e-9);
    KEEL_CHECK_NEAR(rig.controller->getParamNormalized(sustainId), 0.0, 1e-6);
    KEEL_CHECK(rig.handler.restarts > restartsBefore); // the host is told to rescan the values
    KEEL_REQUIRE_EQ(rig.controller->setParamNormalized(info.id, 0.5), St::kResultOk);
    KEEL_CHECK(rig.controller->getParamNormalized(unisonId) > 0.6); // Pad: unison 3 of 1..4
    KEEL_CHECK_NEAR(rig.controller->getParamNormalized(info.id), 0.5, 1e-9);

    // A program change by automation is applied on the main thread's pump.
    Block block(false); // the synth has no input bus
    block.params.add(info.id, 0, 0.0); // Init
    KEEL_REQUIRE_EQ(rig.processor->process(block.data), St::kResultOk);
    KEEL_CHECK_NEAR(rig.controller->getParamNormalized(info.id), 0.5, 1e-9); // not yet
    fv::pumpMainThread(rig.object);
    KEEL_CHECK_NEAR(rig.controller->getParamNormalized(info.id), 0.0, 1e-9);
    KEEL_CHECK_NEAR(rig.controller->getParamNormalized(sustainId), 0.7, 1e-6);
}

namespace {
// An older engine's program table for the poly synth: program 1 recalls Pluck where the newest recalls Pad.
std::uint32_t gEngineAsked = 0;
std::span<const presets::FactoryPreset> pluckAtOne(std::uint32_t engine) {
    gEngineAsked = engine;
    static const std::vector<presets::FactoryPreset> table = [] {
        const std::span<const presets::FactoryPreset> newest = examples::PolySynth::factoryPresets();
        return std::vector<presets::FactoryPreset>{newest[0], newest[2]}; // Init, then Pluck at index 1; no index 2
    }();
    return std::span<const presets::FactoryPreset>(table);
}
} // namespace

// A program change recalls the program of the engine version the instance's state plays on, when the model
// keeps its programs per engine (Chaos Engine's ask of 2026-11-13): an older project whose host recalls a
// program by number keeps its engine. An index the older table lacks falls back to the newest program.
KEEL_TEST(vst3_a_program_change_recalls_the_program_of_the_engine_the_state_plays_on) {
    static fv::Definition definition = fv::definitionFor<examples::PolySynth>();
    definition.factoryPresetsOnEngine = &pluckAtOne;
    Rig rig(definition);
    KEEL_REQUIRE(rig.ok());
    KEEL_REQUIRE(rig.start(48000.0, 64));
    const St::int32 count = rig.controller->getParameterCount();
    Vst::ParameterInfo info{};
    KEEL_REQUIRE_EQ(rig.controller->getParameterInfo(count - 1, info), St::kResultOk);
    KEEL_REQUIRE((info.flags & Vst::ParameterInfo::kIsProgramChange) != 0);
    const Vst::ParamID sustainId = rig.paramId(9);
    const Vst::ParamID unisonId = rig.paramId(1);
    Vst::String128 text{};
    KEEL_REQUIRE_EQ(rig.controller->getParamStringByValue(info.id, 0.5, text), St::kResultOk);
    KEEL_CHECK(ascii(text) == "Pad"); // the host lists the newest programs' names
    gEngineAsked = 0;
    KEEL_REQUIRE_EQ(rig.controller->setParamNormalized(info.id, 0.5), St::kResultOk);
    KEEL_CHECK_EQ(gEngineAsked, fv::instanceOf(rig.object)->engine());
    KEEL_CHECK_NEAR(rig.controller->getParamNormalized(sustainId), 0.0, 1e-6); // Pluck, as the older table keeps it
    KEEL_CHECK(rig.controller->getParamNormalized(unisonId) < 0.6);              // not Pad's three voices
    KEEL_REQUIRE_EQ(rig.controller->setParamNormalized(info.id, 1.0), St::kResultOk); // index 2: not in the table
    KEEL_CHECK_NEAR(rig.controller->getParamNormalized(sustainId), 0.0, 1e-6); // the newest Pluck
    KEEL_CHECK_NEAR(rig.controller->getParamNormalized(info.id), 1.0, 1e-9);
    // A model with one table is recalled from it, as before.
    KEEL_CHECK(fv::definitionFor<examples::PolySynth>().factoryPresetsOnEngine == nullptr);
}

#if KEEL_OS_WINDOWS
// The same program change by automation with no editor and no pump, which is every real host without
// an editor open: until 2026-09-24 it was stored for a main thread that never ran, and never applied.
// The thread that initialised the plug-in applies it from its message loop.
KEEL_TEST(vst3_a_program_change_by_automation_applies_without_an_editor) {
    Rig rig(fv::definitionFor<examples::PolySynth>());
    KEEL_REQUIRE(rig.ok());
    KEEL_REQUIRE(rig.start(48000.0, 64));
    const St::int32 count = rig.controller->getParameterCount();
    Vst::ParameterInfo info{};
    KEEL_REQUIRE_EQ(rig.controller->getParameterInfo(count - 1, info), St::kResultOk);
    KEEL_REQUIRE((info.flags & Vst::ParameterInfo::kIsProgramChange) != 0);
    KEEL_REQUIRE_EQ(rig.controller->setParamNormalized(info.id, 0.5), St::kResultOk); // Pad
    Block block(false);
    block.params.add(info.id, 0, 0.0); // Init, by automation
    KEEL_REQUIRE_EQ(rig.processor->process(block.data), St::kResultOk);
    KEEL_CHECK_NEAR(rig.controller->getParamNormalized(info.id), 0.5, 1e-9); // not on the audio thread
    const double waited = runMessageLoop([&] { return rig.controller->getParamNormalized(info.id) < 0.25; }, 2.0);
    KEEL_CHECK_NEAR(rig.controller->getParamNormalized(info.id), 0.0, 1e-9);
    std::printf("    the automated program change applied after %.0f ms of the UI thread's message loop\n", waited * 1000.0);
}
#endif

KEEL_TEST(vst3_program_data_and_attributes_describe_each_factory_preset) {
    Rig rig(fv::definitionFor<examples::PolySynth>());
    KEEL_REQUIRE(rig.ok());
    KEEL_REQUIRE(rig.start(48000.0, 64));
    Vst::IUnitInfo* units = nullptr;
    KEEL_REQUIRE_EQ(rig.object->queryInterface(Vst::IUnitInfo::iid, reinterpret_cast<void**>(&units)), St::kResultOk);
    Vst::ProgramListInfo list{};
    KEEL_REQUIRE_EQ(units->getProgramListInfo(0, list), St::kResultOk);

    // What a host may ask about a program: only what is genuinely recorded gets an answer.
    Vst::String128 value{};
    KEEL_REQUIRE_EQ(units->getProgramInfo(list.id, 1, Vst::PresetAttributes::kName, value), St::kResultOk);
    KEEL_CHECK(ascii(value) == "Pad");
    // The category comes from the preset's own tags, where "Factory" is where it came from and
    // "Pad" is what it is; the table's fallback category alone would have said "Factory".
    KEEL_REQUIRE_EQ(units->getProgramInfo(list.id, 1, Vst::PresetAttributes::kInstrument, value), St::kResultOk);
    KEEL_CHECK(ascii(value) == "Pad");
    KEEL_REQUIRE_EQ(units->getProgramInfo(list.id, 0, Vst::PresetAttributes::kPlugInName, value), St::kResultOk);
    KEEL_CHECK(ascii(value) == std::string(examples::PolySynth::spec().name));
    KEEL_REQUIRE_EQ(units->getProgramInfo(list.id, 0, Vst::PresetAttributes::kPlugInCategory, value), St::kResultOk);
    KEEL_CHECK(ascii(value) == "Instrument|Synth");
    KEEL_CHECK_EQ(units->getProgramInfo(list.id, 0, Vst::PresetAttributes::kStyle, value), St::kResultFalse);
    KEEL_CHECK_EQ(units->getProgramInfo(list.id, 9, Vst::PresetAttributes::kName, value), St::kResultFalse);
    KEEL_CHECK_EQ(units->getProgramInfo(list.id + 1, 0, Vst::PresetAttributes::kName, value), St::kResultFalse);
    units->release();

    // IProgramListData: the program's state, without loading it first.
    Vst::IProgramListData* data = nullptr;
    KEEL_REQUIRE_EQ(rig.object->queryInterface(Vst::IProgramListData::iid, reinterpret_cast<void**>(&data)), St::kResultOk);
    KEEL_CHECK_EQ(data->programDataSupported(list.id), St::kResultTrue);
    KEEL_CHECK_EQ(data->programDataSupported(list.id + 1), St::kResultFalse);
    MemoryStream program;
    KEEL_REQUIRE_EQ(data->getProgramData(list.id, 1, &program), St::kResultOk);
    KEEL_CHECK(!program.bytes.empty());
    KEEL_CHECK_EQ(data->getProgramData(list.id, 3, &program), St::kInvalidArgument);
    KEEL_CHECK_EQ(data->getProgramData(list.id, 1, nullptr), St::kInvalidArgument);
    // A factory program is in the binary: there is nowhere to put a replacement, so it is refused
    // rather than accepted and forgotten.
    KEEL_CHECK_EQ(data->setProgramData(list.id, 1, &program), St::kNotImplemented);
    data->release();

    // The bytes are a state a host can restore, and they are that program: Pad has three unison
    // voices where the default patch has one.
    const Vst::ParamID unisonId = rig.paramId(1);
    KEEL_CHECK(rig.controller->getParamNormalized(unisonId) < 0.6);
    program.position = 0;
    KEEL_REQUIRE_EQ(rig.component->setState(&program), St::kResultOk);
    KEEL_CHECK(rig.controller->getParamNormalized(unisonId) > 0.6);
}

// ---- the sidechain contract (ADR-0049) -----------------------------------------------------------

namespace {

using keel::processor::testing::SidechainModel;

/// A block with two input buses, as a host with a sidechain send delivers them.
struct SideBlock {
    static constexpr St::int32 kFrames = 32;
    float main[2][kFrames]{};
    float side[2][kFrames]{};
    float out[2][kFrames]{};
    float* mainPointers[2] = {main[0], main[1]};
    float* sidePointers[2] = {side[0], side[1]};
    float* outPointers[2] = {out[0], out[1]};
    Vst::AudioBusBuffers inBuses[2]{};
    Vst::AudioBusBuffers outBus{};
    ParamChanges params;
    ParamChanges outParams;
    EventList events;
    EventList outEvents;
    Vst::ProcessData data{};

    explicit SideBlock(St::int32 inputBuses = 2) {
        for (St::int32 f = 0; f < kFrames; ++f) {
            main[0][f] = main[1][f] = 0.25f;
            side[0][f] = side[1][f] = 1.0f;
            out[0][f] = out[1][f] = -9.0f;
        }
        inBuses[0].numChannels = 2;
        inBuses[0].channelBuffers32 = mainPointers;
        inBuses[0].silenceFlags = 0;
        inBuses[1].numChannels = 2;
        inBuses[1].channelBuffers32 = sidePointers;
        inBuses[1].silenceFlags = 0;
        outBus.numChannels = 2;
        outBus.channelBuffers32 = outPointers;
        outBus.silenceFlags = 0;
        data.processMode = Vst::kRealtime;
        data.symbolicSampleSize = Vst::kSample32;
        data.numSamples = kFrames;
        data.numInputs = inputBuses;
        data.numOutputs = 1;
        data.inputs = inBuses;
        data.outputs = &outBus;
        data.inputParameterChanges = &params;
        data.outputParameterChanges = &outParams;
        data.inputEvents = &events;
        data.outputEvents = &outEvents;
        data.processContext = nullptr;
    }
};

/// Stop, change what only changes while deactivated, and start again.
bool reactivate(Rig& rig, bool sidechainActive) {
    static_cast<void>(rig.processor->setProcessing(0));
    static_cast<void>(rig.component->setActive(0));
    if (rig.component->activateBus(Vst::kAudio, Vst::kInput, 1, sidechainActive ? 1 : 0) != St::kResultOk) {
        return false;
    }
    return rig.component->setActive(1) == St::kResultOk && rig.processor->setProcessing(1) == St::kResultOk;
}

} // namespace

KEEL_TEST(vst3_sidechain_bus_is_aux_and_off_until_the_host_activates_it) {
    Rig rig(fv::definitionFor<SidechainModel>());
    KEEL_REQUIRE(rig.ok());
    KEEL_REQUIRE(rig.start(48000.0, SideBlock::kFrames));
    KEEL_CHECK_EQ(rig.component->getBusCount(Vst::kAudio, Vst::kInput), 2);

    Vst::BusInfo info{};
    KEEL_REQUIRE_EQ(rig.component->getBusInfo(Vst::kAudio, Vst::kInput, 0, info), St::kResultOk);
    KEEL_CHECK_EQ(info.busType, static_cast<St::int32>(Vst::kMain));
    KEEL_CHECK((info.flags & Vst::BusInfo::kDefaultActive) != 0u);
    KEEL_REQUIRE_EQ(rig.component->getBusInfo(Vst::kAudio, Vst::kInput, 1, info), St::kResultOk);
    KEEL_CHECK_EQ(info.busType, static_cast<St::int32>(Vst::kAux));     // BusKind::Sidechain
    KEEL_CHECK((info.flags & Vst::BusInfo::kDefaultActive) == 0u);      // optional: the host chooses
    KEEL_CHECK(ascii(info.name) == "sidechain");

    // An optional bus starts inactive, as the flags say, and Live leaves it that way until somebody
    // chooses a source: the model reads silence at the configured width, not an empty view.
    SideBlock block;
    KEEL_REQUIRE_EQ(rig.processor->process(block.data), St::kResultOk);
    const SidechainModel* model = rig.instance().modelAs<SidechainModel>();
    KEEL_REQUIRE(model != nullptr);
    KEEL_CHECK_FALSE(model->seen().active);
    KEEL_CHECK_EQ(model->seen().channels, 2u);
    KEEL_CHECK(model->seen().constantMask == processor::allConstant(2));
    KEEL_CHECK_EQ(model->seen().absoluteSum, 0.0f); // although the host handed over live samples
    KEEL_CHECK_NEAR(block.out[0][3], 0.25f, 1e-6f);

    // activateBus applies at the next setActive(true), and then the sidechain reaches the model.
    KEEL_REQUIRE(reactivate(rig, true));
    SideBlock live;
    KEEL_REQUIRE_EQ(rig.processor->process(live.data), St::kResultOk);
    KEEL_CHECK(model->seen().active);
    KEEL_CHECK_NEAR(live.out[0][3], 1.25f, 1e-6f); // 0.25 main + 1.0 sidechain
}

KEEL_TEST(vst3_a_sidechain_the_host_leaves_out_reaches_the_model_as_silence) {
    Rig rig(fv::definitionFor<SidechainModel>());
    KEEL_REQUIRE(rig.ok());
    KEEL_REQUIRE(rig.start(48000.0, SideBlock::kFrames));
    KEEL_REQUIRE(reactivate(rig, true));
    const SidechainModel* model = rig.instance().modelAs<SidechainModel>();
    KEEL_REQUIRE(model != nullptr);

    // One input bus in the call although the component has two.
    SideBlock single(1);
    KEEL_REQUIRE_EQ(rig.processor->process(single.data), St::kResultOk);
    KEEL_CHECK(model->seen().active); // activated, but nothing is routed to it
    KEEL_CHECK_EQ(model->seen().channels, 2u);
    KEEL_CHECK_EQ(model->seen().absoluteSum, 0.0f);
    KEEL_CHECK_NEAR(single.out[0][3], 0.25f, 1e-6f);

    // The channel array kept with null sample pointers (ivstaudioprocessor.h).
    SideBlock nulled;
    nulled.sidePointers[0] = nullptr;
    nulled.sidePointers[1] = nullptr;
    KEEL_REQUIRE_EQ(rig.processor->process(nulled.data), St::kResultOk);
    KEEL_CHECK_EQ(model->seen().channels, 2u);
    KEEL_CHECK_EQ(model->seen().absoluteSum, 0.0f);
    KEEL_CHECK_NEAR(nulled.out[0][3], 0.25f, 1e-6f);

    // Fewer channels than the arrangement: what the host supplied arrives, the rest is silence.
    SideBlock narrow;
    narrow.inBuses[1].numChannels = 1;
    KEEL_REQUIRE_EQ(rig.processor->process(narrow.data), St::kResultOk);
    KEEL_CHECK(model->seen().constantMask == processor::markConstant(0, 1));
    KEEL_CHECK_NEAR(narrow.out[0][3], 1.25f, 1e-6f);
    KEEL_CHECK_NEAR(narrow.out[1][3], 0.25f, 1e-6f);
}

namespace {

/// A model whose output never settles: it reports processor::kInfiniteTail.
class InfiniteTailModel : public GainModel {
public:
    [[nodiscard]] static const processor::Spec& spec() {
        static const processor::Spec kSpec = [] {
            processor::Spec s = GainModel::spec();
            s.id = "org.keel.test.infinite-tail";
            s.name = "Keel Infinite Tail Test";
            return s;
        }();
        return kSpec;
    }
    [[nodiscard]] base::Frames tail() const noexcept { return processor::kInfiniteTail; }
};

} // namespace

KEEL_TEST(vst3_an_infinite_tail_is_translated_by_name) {
    // The two values coincide today; the adapter translates by name so that neither Frames nor the
    // SDK's constant can change under a product that reports the infinite tail (Bad Memory, 2026-09-19).
    static_assert(sizeof(base::Frames) == 4);
    static_assert(processor::kInfiniteTail == static_cast<base::Frames>(Vst::kInfiniteTail));
    Rig rig(fv::definitionFor<InfiniteTailModel>());
    KEEL_REQUIRE(rig.ok());
    Vst::ProcessSetup setup{Vst::kRealtime, Vst::kSample32, 128, 44100.0};
    KEEL_REQUIRE_EQ(rig.processor->setupProcessing(setup), St::kResultOk);
    KEEL_REQUIRE_EQ(rig.component->setActive(1), St::kResultOk);
    KEEL_CHECK_EQ(rig.processor->getTailSamples(), static_cast<St::uint32>(Vst::kInfiniteTail));
    KEEL_CHECK_EQ(rig.component->setActive(0), St::kResultOk);
}

namespace {
std::uint32_t constructionRequests = 0;
std::uint32_t constructionFactories = 0;
std::unique_ptr<processor::Instance> requestingFactory(const base::NonRealtime& nrt, processor::HostLink& host) {
    ++constructionFactories;
    // A product factory can restore initial state before returning its instance.
    // The adapter's HostLink is already handed to it, so every request must see
    // initialized adapter members.
    auto instance = fv::makeInstance<GainModel>(nrt, host);
    host.requestParameterRescan(processor::RescanValues | processor::RescanText);
    constructionRequests |= 1u;
    host.requestRestart();
    constructionRequests |= 2u;
    host.latencyChanged(16);
    constructionRequests |= 4u;
    host.tailChanged(64);
    constructionRequests |= 8u;
    host.stateDirty();
    constructionRequests |= 16u;
    host.requestResize(640, 480);
    constructionRequests |= 32u;
    host.requestMainThreadCallback();
    constructionRequests |= 64u;
    host.requestFlush();
    constructionRequests |= 128u;
    return instance;
}
fv::Definition requestingDefinition() {
    fv::Definition definition = fv::definitionFor<GainModel>();
    definition.create = &requestingFactory;
    return definition;
}
} // namespace

KEEL_TEST(vst3_construction_host_callbacks_are_safe_before_a_handler_or_view_exists) {
    constructionRequests = constructionFactories = 0;
    Rig baseline(fv::definitionFor<GainModel>());
    KEEL_REQUIRE(baseline.ok());
    auto definition = requestingDefinition();
    for (int iteration = 0; iteration < 8; ++iteration) {
        constructionRequests = 0;
        Rig rig(definition);
        KEEL_REQUIRE(rig.ok());
        KEEL_CHECK_EQ(constructionRequests, 255u);
        // Instance contributes its framework bypass parameter; compare with the
        // ordinary factory.
        KEEL_CHECK_EQ(rig.controller->getParameterCount(), baseline.controller->getParameterCount());
        KEEL_CHECK_EQ(rig.instance().parameters().size(), baseline.instance().parameters().size());
        for (std::uint32_t i = 0; i < baseline.instance().parameters().size(); ++i) {
            KEEL_CHECK_EQ(rig.paramId(static_cast<int>(i)), baseline.paramId(static_cast<int>(i)));
        }
        KEEL_CHECK_EQ(rig.component->getBusCount(Vst::kAudio, Vst::kInput),
                      baseline.component->getBusCount(Vst::kAudio, Vst::kInput));
        KEEL_CHECK_EQ(rig.component->getBusCount(Vst::kAudio, Vst::kOutput),
                      baseline.component->getBusCount(Vst::kAudio, Vst::kOutput));
        KEEL_REQUIRE_EQ(rig.component->initialize(&rig.host), St::kResultOk);
        KEEL_CHECK_EQ(rig.controller->setComponentHandler(&rig.handler), St::kResultOk);
        KEEL_CHECK_EQ(rig.handler.restarts,
                      0); // early requests have no attached host recipient
        KEEL_CHECK_EQ(rig.handler.dirtyCalls, 0);
        auto& host = rig.instance().host();
        host.requestParameterRescan(processor::RescanValues);
        KEEL_CHECK_EQ(rig.handler.restarts, 1);
        KEEL_CHECK_EQ(rig.handler.lastRestartFlags, Vst::kParamValuesChanged); // values alone: the titles are the table's
        host.requestParameterRescan(processor::RescanValues | processor::RescanText);
        KEEL_CHECK_EQ(rig.handler.restarts, 2);
        KEEL_CHECK_EQ(rig.handler.lastRestartFlags, Vst::kParamValuesChanged | Vst::kParamTitlesChanged);
        host.requestParameterRescan(0); // no flag says what changed: both
        KEEL_CHECK_EQ(rig.handler.restarts, 3);
        KEEL_CHECK_EQ(rig.handler.lastRestartFlags, Vst::kParamValuesChanged | Vst::kParamTitlesChanged);
        host.requestRestart();
        KEEL_CHECK_EQ(rig.handler.restarts, 4);
        KEEL_CHECK_EQ(rig.handler.lastRestartFlags, Vst::kIoChanged | Vst::kLatencyChanged);
        host.latencyChanged(32);
        KEEL_CHECK_EQ(rig.handler.lastRestartFlags, Vst::kLatencyChanged);
        host.stateDirty();
        KEEL_CHECK_EQ(rig.handler.restarts, 5);
        KEEL_CHECK_EQ(rig.handler.dirtyCalls, 1);
        KEEL_CHECK_EQ(rig.controller->setComponentHandler(nullptr), St::kResultOk);
    }
    KEEL_CHECK_EQ(constructionFactories, 8u);
}

KEEL_TEST(vst3_construction_host_callbacks_are_safe_through_the_public_factory) {
    constructionRequests = constructionFactories = 0;
    Rig baseline(fv::definitionFor<GainModel>());
    KEEL_REQUIRE(baseline.ok());
    auto definition = requestingDefinition();
    St::IPluginFactory* factory = fv::createFactory(definition);
    KEEL_REQUIRE(factory != nullptr);
    St::PClassInfo info{};
    KEEL_REQUIRE_EQ(factory->getClassInfo(0, &info), St::kResultOk);
    KEEL_CHECK(std::memcmp(info.cid, definition.classId, sizeof(St::TUID)) == 0);
    void* object = nullptr;
    KEEL_REQUIRE_EQ(factory->createInstance(definition.classId, Vst::IComponent::iid, &object), St::kResultOk);
    auto* component = static_cast<Vst::IComponent*>(object);
    KEEL_REQUIRE(component != nullptr);
    KEEL_CHECK_EQ(constructionFactories, 1u);
    KEEL_CHECK_EQ(constructionRequests, 255u);
    auto* instance = fv::instanceOf(component);
    KEEL_REQUIRE(instance != nullptr);
    KEEL_CHECK_EQ(instance->parameters().size(), baseline.instance().parameters().size());
    KEEL_CHECK_EQ(component->release(), 0u);
    KEEL_CHECK_EQ(factory->release(), 0u);
}
