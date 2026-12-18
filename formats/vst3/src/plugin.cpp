#include <keel/formats/vst3/plugin.hpp>

#include "echo_filter.hpp"
#include "main_thread.hpp"

#include <keel/audio/view.hpp>
#include <keel/base/assert.hpp>
#include <keel/base/mutex.hpp>
#include <keel/base/rt_guard.hpp>
#include <keel/events/midi1.hpp>
#include <keel/events/stream.hpp>
#include <keel/events/transport.hpp>
#include <keel/params/automation_inbox.hpp>
#include <keel/params/mapping.hpp>
#include <keel/params/spec.hpp>
#include <keel/params/table.hpp>
#include <keel/processor/block.hpp>
#include <keel/processor/configure.hpp>
#include <keel/presets/library.hpp>
#include <keel/processor/state_context.hpp>
#include <keel/rt/scope.hpp>
#if KEEL_HAS_UI
#include "view_keys.hpp"
#include <keel/ui/bind/binding.hpp>
#include <keel/ui/gpu/renderer.hpp>
#include <keel/ui/platform/window.hpp>
#include <keel/ui/text/font.hpp>
#endif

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

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <new>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace keel::formats::vst3 {
namespace {

using Steinberg::int16;
using Steinberg::int32;
using Steinberg::tresult;
using Steinberg::TUID;
using Steinberg::uint32;
using Steinberg::kInvalidArgument;
using Steinberg::kNoInterface;
using Steinberg::kNotImplemented;
using Steinberg::kResultFalse;
using Steinberg::kResultOk;
using Steinberg::kResultTrue;
namespace Vst = Steinberg::Vst;

/// One block's events (events::kBlockEventCapacity), which mod::Runtime sizes its controller queue for.
constexpr std::uint32_t kEventCapacity = events::kBlockEventCapacity;
static_assert(kEventCapacity <= events::kBlockEventCapacity,
              "a block may bring no more events than mod::Runtime's controller queue is sized for: raise events::kBlockEventCapacity");
constexpr std::size_t kStateChunk = 16384;
/// Values reported to the host and not yet taken by the audio thread (detail::EchoFilter): each
/// drain reports at most one per parameter, and the audio thread takes them every block.
constexpr std::uint32_t kEchoRecords = 2 * params::kMaxParams;
constexpr std::uint32_t kNone = 0xFFFFFFFFu;

// Parameter ids. Table parameters use their id hash folded below the MIDI range; the hidden
// MIDI controller parameters (IMidiMapping) sit above it: one per event input bus, channel and
// controller number (0..127 plus after-touch and pitch bend).
constexpr Vst::ParamID kMidiParamBase = 0x7F000000u;
/// The program list over the model's factory presets (docs/PRESETS.md §3) and its program-change
/// parameter; the parameter id sits just below the MIDI range and steps down past any table id it
/// would collide with (programParamId()).
constexpr Vst::ProgramListID kProgramListId = 1;
constexpr Vst::ParamID kProgramParamBase = kMidiParamBase - 1;
constexpr std::uint32_t kMidiControllers = Vst::kCountCtrlNumber; // 130
constexpr std::uint32_t kMidiChannels = 16;
constexpr std::uint32_t kMidiParamsPerBus = kMidiChannels * kMidiControllers;
constexpr std::uint32_t kMaxActiveNotes = 64;

[[nodiscard]] constexpr Vst::ParamID tableParamId(std::uint32_t hash) noexcept { return hash % kMidiParamBase; }
[[nodiscard]] constexpr Vst::ParamID midiParamId(std::uint32_t bus, std::uint32_t channel, std::uint32_t controller) noexcept {
    return kMidiParamBase + bus * kMidiParamsPerBus + channel * kMidiControllers + controller;
}

// ---- host streams -------------------------------------------------------------------------------------

/// Writes every byte to a host stream, in the chunks the stream is willing to take.
[[nodiscard]] bool writeAll(Steinberg::IBStream& stream, std::span<const std::byte> bytes) noexcept {
    std::size_t written = 0;
    while (written < bytes.size()) {
        int32 n = 0;
        const int32 chunk = static_cast<int32>(std::min<std::size_t>(bytes.size() - written, kStateChunk));
        if (stream.write(const_cast<std::byte*>(bytes.data() + written), chunk, &n) != kResultOk || n <= 0) {
            return false;
        }
        written += static_cast<std::size_t>(n);
    }
    return true;
}

/// Reads a host stream to its end, in whatever pieces the stream gives; empty when it gave nothing.
[[nodiscard]] std::vector<std::byte> readAll(Steinberg::IBStream& stream) {
    std::vector<std::byte> bytes;
    for (;;) {
        const std::size_t offset = bytes.size();
        bytes.resize(offset + kStateChunk);
        int32 read = 0;
        const tresult result = stream.read(bytes.data() + offset, static_cast<int32>(kStateChunk), &read);
        if (result != kResultOk || read <= 0) {
            bytes.resize(offset);
            return bytes;
        }
        bytes.resize(offset + static_cast<std::size_t>(read));
    }
}

// ---- the control mutex and the host -----------------------------------------------------------------------
// Nothing here calls the host while it holds Instance::controlMutex() (KEEL SUPPORT 2026-12-07, from the
// Cardelli's Synthesizer chat). A host may pump its message loop inside any call it receives, which runs
// this object's tick again on the same thread, and the mutex is not recursive; or it may wait inside one
// for a thread of its own that is in getState or setState, which take the mutex. Both happened in Live:
// the process ended, or its UI thread waited for ever. What a host is told under the mutex is owed instead
// (Plugin::owe) and told once the mutex is free, on the host's UI thread (Plugin::deliverToHost).

/// The control mutex if it is free, never waited for: the UI thread's tick skips its locked work while
/// another thread holds it, and while this thread does (the mutex refuses re-entry, and a try is no way
/// past that).
class TryLock {
public:
    explicit TryLock(base::Mutex& mutex) noexcept : mutex_(mutex), held_(mutex.tryLock()) {}
    ~TryLock() {
        if (held_) {
            mutex_.unlock();
        }
    }
    TryLock(const TryLock&) = delete;
    TryLock& operator=(const TryLock&) = delete;
    [[nodiscard]] explicit operator bool() const noexcept { return held_; }

private:
    base::Mutex& mutex_;
    bool held_;
};

/// What a parameter rescan (processor::ParameterRescan) asks of a VST3 host. Values alone ask for values
/// alone: titles, units, ranges and flags come from the table, which a preset load does not touch, and a
/// host told they changed reads every one of them again (some 2,080 for Cardelli's Synthesizer at every
/// state or preset load). Anything more, or no flag at all, asks for both.
[[nodiscard]] constexpr int32 restartFlagsOf(std::uint32_t rescan) noexcept {
    return rescan == processor::RescanValues ? Vst::kParamValuesChanged : (Vst::kParamValuesChanged | Vst::kParamTitlesChanged);
}

// ---- text ---------------------------------------------------------------------------------------------

/// UTF-8 to UTF-16 into a String128-sized buffer (always terminated).
void toString128(const char* utf8, Vst::TChar* out, std::size_t capacity = 128) noexcept {
    std::size_t n = 0;
    if (utf8 != nullptr) {
        const auto* s = reinterpret_cast<const unsigned char*>(utf8);
        while (*s != 0 && n + 1 < capacity) {
            std::uint32_t code = 0;
            std::size_t extra = 0;
            if (*s < 0x80) {
                code = *s;
            } else if ((*s & 0xE0) == 0xC0) {
                code = *s & 0x1F;
                extra = 1;
            } else if ((*s & 0xF0) == 0xE0) {
                code = *s & 0x0F;
                extra = 2;
            } else if ((*s & 0xF8) == 0xF0) {
                code = *s & 0x07;
                extra = 3;
            } else {
                ++s;
                continue;
            }
            ++s;
            bool valid = true;
            for (std::size_t i = 0; i < extra; ++i, ++s) {
                if ((*s & 0xC0) != 0x80) {
                    valid = false;
                    break;
                }
                code = (code << 6) | (*s & 0x3F);
            }
            if (!valid) {
                break;
            }
            if (code >= 0x10000) {
                if (n + 2 >= capacity) {
                    break;
                }
                code -= 0x10000;
                out[n++] = static_cast<Vst::TChar>(0xD800 + (code >> 10));
                out[n++] = static_cast<Vst::TChar>(0xDC00 + (code & 0x3FF));
            } else {
                out[n++] = static_cast<Vst::TChar>(code);
            }
        }
    }
    out[n] = 0;
}

/// UTF-16 to UTF-8 (terminated; truncates at the capacity).
void fromString128(const Vst::TChar* in, char* out, std::size_t capacity) noexcept {
    std::size_t n = 0;
    if (in != nullptr) {
        for (std::size_t i = 0; in[i] != 0 && i < 128; ++i) {
            std::uint32_t code = in[i];
            if (code >= 0xD800 && code <= 0xDBFF && in[i + 1] >= 0xDC00 && in[i + 1] <= 0xDFFF) {
                code = 0x10000 + ((code - 0xD800) << 10) + (in[i + 1] - 0xDC00);
                ++i;
            }
            char bytes[4];
            std::size_t count = 0;
            if (code < 0x80) {
                bytes[count++] = static_cast<char>(code);
            } else if (code < 0x800) {
                bytes[count++] = static_cast<char>(0xC0 | (code >> 6));
                bytes[count++] = static_cast<char>(0x80 | (code & 0x3F));
            } else if (code < 0x10000) {
                bytes[count++] = static_cast<char>(0xE0 | (code >> 12));
                bytes[count++] = static_cast<char>(0x80 | ((code >> 6) & 0x3F));
                bytes[count++] = static_cast<char>(0x80 | (code & 0x3F));
            } else {
                bytes[count++] = static_cast<char>(0xF0 | (code >> 18));
                bytes[count++] = static_cast<char>(0x80 | ((code >> 12) & 0x3F));
                bytes[count++] = static_cast<char>(0x80 | ((code >> 6) & 0x3F));
                bytes[count++] = static_cast<char>(0x80 | (code & 0x3F));
            }
            if (n + count + 1 > capacity) {
                break;
            }
            std::memcpy(out + n, bytes, count);
            n += count;
        }
    }
    if (capacity > 0) {
        out[n] = '\0';
    }
}

// ---- layouts --------------------------------------------------------------------------------------------

[[nodiscard]] Vst::SpeakerArrangement arrangementOf(const audio::ChannelLayout& layout) noexcept {
    using audio::ChannelLayout;
    if (layout == ChannelLayout::mono()) {
        return Vst::SpeakerArr::kMono;
    }
    if (layout == ChannelLayout::stereo()) {
        return Vst::SpeakerArr::kStereo;
    }
    if (layout == ChannelLayout::lcr()) {
        return Vst::SpeakerArr::k30Cine;
    }
    if (layout == ChannelLayout::quad()) {
        return Vst::SpeakerArr::k40Music;
    }
    if (layout == ChannelLayout::surround50()) {
        return Vst::SpeakerArr::k50;
    }
    if (layout == ChannelLayout::surround51()) {
        return Vst::SpeakerArr::k51;
    }
    if (layout == ChannelLayout::surround70()) {
        return Vst::SpeakerArr::k70Music;
    }
    if (layout == ChannelLayout::surround71()) {
        return Vst::SpeakerArr::k71Music;
    }
    if (layout == ChannelLayout::surround714()) {
        return Vst::SpeakerArr::k71_4;
    }
    if (layout.kind == audio::LayoutKind::Ambisonic) {
        switch (layout.ambisonicOrder) {
        case 1: return Vst::SpeakerArr::kAmbi1stOrderACN;
        case 2: return Vst::SpeakerArr::kAmbi2cdOrderACN;
        case 3: return Vst::SpeakerArr::kAmbi3rdOrderACN;
        case 4: return Vst::SpeakerArr::kAmbi4thOrderACN;
        default: break;
        }
    }
    // Discrete or unnamed: the first N speaker bits, which hosts treat as N channels.
    const std::uint32_t n = std::min<std::uint32_t>(layout.channelCount(), 64);
    return n >= 64 ? ~Vst::SpeakerArrangement{0} : ((Vst::SpeakerArrangement{1} << n) - 1);
}

/// The layout a bus would use for `arrangement`: a named layout when the arrangement is one the
/// bus supports, else a discrete layout of the arrangement's channel count.
[[nodiscard]] audio::ChannelLayout layoutOf(Vst::SpeakerArrangement arrangement, const processor::BusSpec& bus) noexcept {
    for (const audio::ChannelLayout& candidate : bus.supportedLayouts) {
        if (arrangementOf(candidate) == arrangement) {
            return candidate;
        }
    }
    const int32 count = Vst::SpeakerArr::getChannelCount(arrangement);
    return audio::ChannelLayout::discrete(count > 0 ? static_cast<std::uint32_t>(count) : 0u);
}

// ---- values ---------------------------------------------------------------------------------------------

[[nodiscard]] events::ExpressionKind expressionKindOf(Vst::NoteExpressionTypeID id, bool& known) noexcept {
    known = true;
    switch (id) {
    case Vst::kVolumeTypeID: return events::ExpressionKind::Volume;
    case Vst::kPanTypeID: return events::ExpressionKind::Pan;
    case Vst::kTuningTypeID: return events::ExpressionKind::Tuning;
    case Vst::kVibratoTypeID: return events::ExpressionKind::Vibrato;
    case Vst::kExpressionTypeID: return events::ExpressionKind::Expression;
    case Vst::kBrightnessTypeID: return events::ExpressionKind::Brightness;
    default:
        known = false;
        return events::ExpressionKind::Pressure;
    }
}

[[nodiscard]] Vst::NoteExpressionTypeID expressionIdOf(events::ExpressionKind kind) noexcept {
    switch (kind) {
    case events::ExpressionKind::Volume: return Vst::kVolumeTypeID;
    case events::ExpressionKind::Pan: return Vst::kPanTypeID;
    case events::ExpressionKind::Tuning: return Vst::kTuningTypeID;
    case events::ExpressionKind::Vibrato: return Vst::kVibratoTypeID;
    case events::ExpressionKind::Expression: return Vst::kExpressionTypeID;
    case events::ExpressionKind::Brightness: return Vst::kBrightnessTypeID;
    case events::ExpressionKind::Pressure: return Vst::kInvalidTypeID;
    }
    return Vst::kInvalidTypeID;
}

/// VST3's normalized note expression to Keel's plain expression value.
[[nodiscard]] double expressionValueIn(events::ExpressionKind kind, double normalized) noexcept {
    switch (kind) {
    case events::ExpressionKind::Volume: return 4.0 * normalized;
    case events::ExpressionKind::Tuning: return (normalized - 0.5) * 240.0;
    default: return normalized;
    }
}

[[nodiscard]] double expressionValueOut(events::ExpressionKind kind, double plain) noexcept {
    switch (kind) {
    case events::ExpressionKind::Volume: return std::clamp(plain / 4.0, 0.0, 1.0);
    case events::ExpressionKind::Tuning: return std::clamp(plain / 240.0 + 0.5, 0.0, 1.0);
    default: return std::clamp(plain, 0.0, 1.0);
    }
}

[[nodiscard]] events::Transport transportOf(const Vst::ProcessContext& c) noexcept {
    events::Transport t;
    t.hasTempo = (c.state & Vst::ProcessContext::kTempoValid) != 0;
    t.bpm = t.hasTempo ? c.tempo : 120.0;
    t.hasTimeSignature = (c.state & Vst::ProcessContext::kTimeSigValid) != 0;
    if (t.hasTimeSignature) {
        t.timeSignature.numerator = static_cast<std::int16_t>(c.timeSigNumerator);
        t.timeSignature.denominator = static_cast<std::int16_t>(c.timeSigDenominator);
    }
    t.hasPosition = true; // projectTimeSamples is always valid
    t.samplePosition = c.projectTimeSamples;
    t.secondsPosition = c.sampleRate > 0.0 ? static_cast<double>(c.projectTimeSamples) / c.sampleRate : 0.0;
    // The host states these two separately, and without them a reader cannot tell a ppq of 0 from the
    // downbeat at the start of a song (keel/events/transport.hpp).
    const bool music = (c.state & Vst::ProcessContext::kProjectTimeMusicValid) != 0;
    t.hasMusicalPosition = music;
    t.ppqPosition = music ? c.projectTimeMusic : 0.0;
    t.hasBarPosition = (c.state & Vst::ProcessContext::kBarPositionValid) != 0;
    t.barStartPpq = t.hasBarPosition ? c.barPositionMusic : 0.0;
    t.hasLoop = (c.state & Vst::ProcessContext::kCycleValid) != 0;
    t.loopStartPpq = t.hasLoop ? c.cycleStartMusic : 0.0;
    t.loopEndPpq = t.hasLoop ? c.cycleEndMusic : 0.0;
    t.playing = (c.state & Vst::ProcessContext::kPlaying) != 0;
    t.recording = (c.state & Vst::ProcessContext::kRecording) != 0;
    t.looping = (c.state & Vst::ProcessContext::kCycleActive) != 0;
    t.preroll = false;
    return t;
}

[[nodiscard]] processor::StateContext contextOf(Steinberg::IBStream* stream) noexcept {
    // The host tells the purpose of a state stream through its attributes; without them a
    // stream is the project's.
    Vst::IStreamAttributes* attributes = nullptr;
    if (stream == nullptr || stream->queryInterface(Vst::IStreamAttributes::iid, reinterpret_cast<void**>(&attributes)) != kResultOk ||
        attributes == nullptr) {
        return processor::StateContext::Project;
    }
    processor::StateContext context = processor::StateContext::Project;
    if (Vst::IAttributeList* list = attributes->getAttributes(); list != nullptr) {
        Vst::String128 type{};
        if (list->getString(Vst::PresetAttributes::kStateType, type, sizeof(type)) == kResultOk) {
            char ascii[128];
            fromString128(type, ascii, sizeof(ascii));
            if (std::strcmp(ascii, Vst::StateType::kProject) != 0) {
                context = processor::StateContext::Preset;
            }
        }
    }
    attributes->release();
    return context;
}

// ---- reference counting -----------------------------------------------------------------------------------

/// Shared by every object the adapter hands to hosts: an atomic count that deletes at zero.
class RefCounted {
public:
    virtual ~RefCounted() = default;
    uint32 retain() noexcept { return static_cast<uint32>(refs_.fetch_add(1, std::memory_order_acq_rel) + 1); }
    uint32 drop() noexcept {
        const std::int32_t left = refs_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (left == 0) {
            delete this;
            return 0;
        }
        return static_cast<uint32>(left);
    }

private:
    std::atomic<std::int32_t> refs_{1};
};

template <class T>
[[nodiscard]] bool iidIs(const TUID iid) noexcept {
    return Steinberg::FUnknownPrivate::iidEqual(iid, T::iid);
}

class Plugin;

#if KEEL_HAS_UI
/// The editor with its scene, fonts and renderer; the embedded window exists while attached. Keeps the
/// size the editor has (docs/adr/0047-resizable-editors.md).
struct Gui final : public ui::platform::WindowListener {
    Gui(const base::NonRealtime& nrt, processor::Instance& instance, EditorFactory factory, Plugin& owner);
    ~Gui() override {
        window.reset();
        editor.reset();
    }
    [[nodiscard]] bool ok() const noexcept { return editor != nullptr && renderer != nullptr; }
    void onTick(ui::platform::Window&) override;
    void onScaleChanged(ui::platform::Window&, float scale) override;

    Plugin* owner;
    std::unique_ptr<ui::text::FontLibrary> fonts;
    std::unique_ptr<ui::Editor> editor;
    std::unique_ptr<ui::gpu::Renderer> renderer;
    std::unique_ptr<ui::platform::Window> window;
    ui::EditorSizing sizing;        ///< the product's policy over the tree's preferred size
    ui::EditorGeometry geometry;    ///< the size the editor has now
    class PlugView* view = nullptr; ///< the view it lives in, told when the monitor's scale changes
    /// Nothing was recorded when the editor was made, and nobody has chosen a size since: it takes
    /// the room of the monitor it opens on (ui::EditorSizing::opening).
    bool fitting = false;
};
#endif

// ---- the plug-in object ------------------------------------------------------------------------------

// The VST3 interfaces are COM-style: no virtual destructor, by design. These objects are destroyed only by
// their own release() (RefCounted, whose destructor is virtual), never through an interface pointer;
// GCC's -Wnon-virtual-dtor says so of every interface base all the same.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wnon-virtual-dtor"
#endif
class Plugin final : public RefCounted,
                     public Vst::IComponent,
                     public Vst::IAudioProcessor,
                     public Vst::IProcessContextRequirements,
                     public Vst::IEditController,
                     public Vst::IEditController2,
                     public Vst::IMidiMapping,
                     public Vst::INoteExpressionController,
                     public Vst::INoteExpressionPhysicalUIMapping,
                     public Vst::IUnitInfo,
                     public Vst::IProgramListData,
                     public detail::MainThreadClient {
public:
    explicit Plugin(const Definition& definition)
        : definition_(&definition), link_(*this),
          context_(nrt_, rt::RealtimeThreadContext::Config{}), eventsIn_(nrt_, kEventCapacity), eventsOut_(nrt_, kEventCapacity) {
        instance_ = definition.create(nrt_, link_);
        const processor::Spec& spec = *definition.spec;
        const params::Table& table = instance_->parameters();
        ids_.reserve(table.size());
        for (std::uint32_t i = 0; i < table.size(); ++i) {
            ids_.emplace_back(tableParamId(table.at(i).id.hash), i);
        }
        std::sort(ids_.begin(), ids_.end());
        for (std::size_t i = 1; i < ids_.size(); ++i) {
            KEEL_ASSERT(ids_[i].first != ids_[i - 1].first); // an id collision would need a different id text
        }
        echoes_.prepare(nrt_, table.size(), kEchoRecords);
        for (const processor::NotePortSpec& port : spec.notePorts) {
            if (port.direction == processor::BusDirection::Input) {
                ++noteInputs_;
                if ((port.dialects & processor::DialectMidi1) != 0) {
                    rawMidi_ = true;
                }
                rawOnly_.push_back(static_cast<std::uint8_t>(port.channelVoice == processor::ChannelVoice::RawOnly ? 1u : 0u));
                bendRange_.push_back(port.bendRangeSemitones);
            } else {
                ++noteOutputs_;
            }
        }
        midiValues_.assign(static_cast<std::size_t>(noteInputs_) * kMidiParamsPerBus, 0.0);
        for (std::uint32_t bus = 0; bus < noteInputs_; ++bus) {
            for (std::uint32_t channel = 0; channel < kMidiChannels; ++channel) {
                midiValues_[static_cast<std::size_t>(bus) * kMidiParamsPerBus + channel * kMidiControllers + Vst::kPitchBend] = 0.5;
            }
        }
        layouts_.reserve(spec.buses.size());
        busActive_.reserve(spec.buses.size());
        for (const processor::BusSpec& bus : spec.buses) {
            layouts_.push_back(bus.defaultLayout());
            busActive_.push_back(!bus.optional);
        }
        // A gesture on every parameter fits without growing; more grows, on a Control thread.
        owed_.reserve(3 * static_cast<std::size_t>(table.size()) + 8);
        batch_.reserve(owed_.capacity());
    }

    ~Plugin() override {
        detail::detachMainThread(*this); // a host that released without terminate()
        if (active_) {
            instance_->deactivate();
        }
        if (handler_ != nullptr) {
            handler_->release();
        }
        if (handler2_ != nullptr) {
            handler2_->release();
        }
    }

    [[nodiscard]] processor::Instance& instance() noexcept { return *instance_; }
    [[nodiscard]] const Definition& definition() const noexcept { return *definition_; }
    [[nodiscard]] Steinberg::FUnknown* identity() noexcept { return static_cast<Vst::IComponent*>(this); }

    // ---- FUnknown -------------------------------------------------------------------------------------
    tresult PLUGIN_API queryInterface(const TUID requested, void** obj) override {
        if (obj == nullptr) {
            return kInvalidArgument;
        }
        *obj = nullptr;
        if (iidIs<Steinberg::FUnknown>(requested) || iidIs<Steinberg::IPluginBase>(requested) || iidIs<Vst::IComponent>(requested)) {
            *obj = static_cast<Vst::IComponent*>(this);
        } else if (iidIs<Vst::IAudioProcessor>(requested)) {
            *obj = static_cast<Vst::IAudioProcessor*>(this);
        } else if (iidIs<Vst::IProcessContextRequirements>(requested)) {
            *obj = static_cast<Vst::IProcessContextRequirements*>(this);
        } else if (iidIs<Vst::IEditController>(requested)) {
            *obj = static_cast<Vst::IEditController*>(this);
        } else if (iidIs<Vst::IEditController2>(requested)) {
            *obj = static_cast<Vst::IEditController2*>(this);
        } else if (iidIs<Vst::IMidiMapping>(requested) && noteInputs_ > 0) {
            *obj = static_cast<Vst::IMidiMapping*>(this);
        } else if (iidIs<Vst::INoteExpressionController>(requested) && noteInputs_ > 0) {
            *obj = static_cast<Vst::INoteExpressionController*>(this);
        } else if (iidIs<Vst::INoteExpressionPhysicalUIMapping>(requested) && noteInputs_ > 0) {
            *obj = static_cast<Vst::INoteExpressionPhysicalUIMapping*>(this);
        } else if (iidIs<Vst::IUnitInfo>(requested)) {
            *obj = static_cast<Vst::IUnitInfo*>(this);
        } else if (iidIs<Vst::IProgramListData>(requested) && programCount() > 0) {
            *obj = static_cast<Vst::IProgramListData*>(this);
        } else {
            return kNoInterface;
        }
        retain();
        return kResultOk;
    }
    uint32 PLUGIN_API addRef() override { return retain(); }
    uint32 PLUGIN_API release() override { return drop(); }

    // ---- IPluginBase (component and controller share the object) --------------------------------------------
    tresult PLUGIN_API initialize(Steinberg::FUnknown* context) override {
        // A shipped bundle never aborts its host: a product that touches the audio thread the wrong
        // way costs its author a defect report, not the user every unsaved project open in the
        // DAW (docs/REALTIME_SAFETY.md RS-8). Tests and tools keep the aborting default.
        base::guard::setHandler(&base::guard::recordAndContinue);
        if (initialized_ == 0 && context != nullptr) {
            Vst::IHostApplication* app = nullptr;
            if (context->queryInterface(Vst::IHostApplication::iid, reinterpret_cast<void**>(&app)) == kResultOk && app != nullptr) {
                Vst::String128 name{};
                if (app->getName(name) == kResultOk) {
                    fromString128(name, hostName_, sizeof(hostName_));
                }
                app->release();
            }
        }
        if (initialized_ == 0) {
            // initialize() comes on the host's UI thread: that thread's message loop now runs this
            // object's main-thread work, with or without an editor (main_thread.hpp).
            detail::attachMainThread(*this);
            // And it is the thread the host hears this object's calls on (deliverToHost).
            uiThread_.store(base::currentThreadId(), std::memory_order_release);
        }
        ++initialized_;
        return kResultOk;
    }
    tresult PLUGIN_API terminate() override {
        if (initialized_ > 0) {
            --initialized_;
        }
        if (initialized_ == 0) {
            detail::detachMainThread(*this); // before the lock: main_thread.cpp never holds its lock and this one together
            {
                base::LockGuard lock(instance_->controlMutex());
                if (active_) {
                    instance_->deactivate();
                    active_ = false;
                    processing_ = false;
                }
            }
            {
                // What was owed was owed to the host that is letting go now.
                base::LockGuard owedLock(owedMutex_);
                owed_.clear();
                owedDirty_ = false;
                owedResize_ = false;
            }
            // Released with no lock held: a release is a call into the host too.
            if (handler_ != nullptr) {
                handler_->release();
                handler_ = nullptr;
            }
            if (handler2_ != nullptr) {
                handler2_->release();
                handler2_ = nullptr;
            }
        }
        return kResultOk;
    }

    // ---- IComponent ----------------------------------------------------------------------------------------
    tresult PLUGIN_API getControllerClassId(TUID) override { return kResultFalse; } // this object is the controller
    tresult PLUGIN_API setIoMode(Vst::IoMode) override { return kResultOk; }

    int32 PLUGIN_API getBusCount(Vst::MediaType type, Vst::BusDirection dir) override {
        const processor::BusDirection direction = dir == Vst::kInput ? processor::BusDirection::Input : processor::BusDirection::Output;
        if (type == Vst::kAudio) {
            return static_cast<int32>(definition_->spec->busCount(direction));
        }
        if (type == Vst::kEvent) {
            return static_cast<int32>(dir == Vst::kInput ? noteInputs_ : noteOutputs_);
        }
        return 0;
    }

    tresult PLUGIN_API getBusInfo(Vst::MediaType type, Vst::BusDirection dir, int32 index, Vst::BusInfo& info) override {
        const processor::BusDirection direction = dir == Vst::kInput ? processor::BusDirection::Input : processor::BusDirection::Output;
        if (type == Vst::kAudio) {
            std::uint32_t specIndex = 0;
            const processor::BusSpec* bus = busAt(direction, index, &specIndex);
            if (bus == nullptr) {
                return kInvalidArgument;
            }
            info.mediaType = Vst::kAudio;
            info.direction = dir;
            info.channelCount = static_cast<int32>(layouts_[specIndex].channelCount());
            toString128(bus->name, info.name);
            info.busType = bus->kind == processor::BusKind::Main ? Vst::kMain : Vst::kAux;
            info.flags = bus->optional ? 0u : static_cast<uint32>(Vst::BusInfo::kDefaultActive);
            return kResultOk;
        }
        if (type == Vst::kEvent) {
            std::uint32_t seen = 0;
            for (const processor::NotePortSpec& port : definition_->spec->notePorts) {
                if (port.direction != direction) {
                    continue;
                }
                if (seen == static_cast<std::uint32_t>(index)) {
                    info.mediaType = Vst::kEvent;
                    info.direction = dir;
                    info.channelCount = 16;
                    toString128(port.name, info.name);
                    info.busType = Vst::kMain;
                    info.flags = Vst::BusInfo::kDefaultActive;
                    return kResultOk;
                }
                ++seen;
            }
        }
        return kInvalidArgument;
    }

    tresult PLUGIN_API getRoutingInfo(Vst::RoutingInfo&, Vst::RoutingInfo&) override { return kResultFalse; }

    tresult PLUGIN_API activateBus(Vst::MediaType type, Vst::BusDirection dir, int32 index, Steinberg::TBool state) override {
        if (type == Vst::kEvent) {
            return index < getBusCount(type, dir) ? kResultOk : kInvalidArgument;
        }
        const processor::BusDirection direction = dir == Vst::kInput ? processor::BusDirection::Input : processor::BusDirection::Output;
        std::uint32_t specIndex = 0;
        if (busAt(direction, index, &specIndex) == nullptr) {
            return kInvalidArgument;
        }
        busActive_[specIndex] = state != 0; // applied at the next setActive(true)
        return kResultOk;
    }

    tresult PLUGIN_API setActive(Steinberg::TBool state) override {
        tresult result = kResultFalse;
        {
            base::LockGuard lock(instance_->controlMutex());
            result = setActiveLocked(state);
        }
        deliverToHost();
        return result;
    }
    tresult setActiveLocked(Steinberg::TBool state) {
        if (state != 0) {
            if (active_) {
                return kResultOk;
            }
            if (sampleRate_ <= 0.0 || maxFrames_ == 0) {
                return kResultFalse; // setupProcessing comes first
            }
            const processor::Spec& spec = *definition_->spec;
            busConfigs_.clear();
            for (std::size_t i = 0; i < spec.buses.size(); ++i) {
                busConfigs_.push_back(processor::BusConfig{layouts_[i], busActive_[i]});
            }
            processor::Configure configure;
            configure.sampleRate = sampleRate_;
            configure.sampleFormat = audio::SampleFormat::Float32;
            configure.minFrames = 1;
            configure.maxFrames = maxFrames_;
            configure.buses = busConfigs_;
            configure.mode = renderMode_;
            configure.nrt = &nrt_;
            // Configured again only if something the model sized for changed, or its latency did: a
            // host reactivates around a device change or the restart a latency change asked for
            // (Instance::configureIfChanged).
            if (!instance_->configureIfChanged(configure).ok() || !instance_->activate().ok()) {
                return kResultFalse;
            }
            inputs_.clear();
            outputs_.clear();
            for (std::size_t i = 0; i < spec.buses.size(); ++i) {
                if (spec.buses[i].direction == processor::BusDirection::Input) {
                    processor::InputBus bus;
                    bus.layout = layouts_[i];
                    bus.active = busActive_[i];
                    inputs_.push_back(bus);
                } else {
                    processor::OutputBus bus;
                    bus.layout = layouts_[i];
                    bus.active = busActive_[i];
                    outputs_.push_back(bus);
                }
            }
            // The scratch a 64-bit block is converted through, sized here because this is where
            // the arrangements are finally known and this is the last Control-thread moment before
            // audio starts: process() may not allocate.
            if (wide_) {
                std::size_t channels = 0;
                for (const processor::InputBus& bus : inputs_) {
                    channels += bus.layout.channelCount();
                }
                for (const processor::OutputBus& bus : outputs_) {
                    channels += bus.layout.channelCount();
                }
                narrowed_.assign(channels * static_cast<std::size_t>(maxFrames_), 0.0f);
                narrowedChannels_.assign(channels, nullptr);
                for (std::size_t c = 0; c < channels; ++c) {
                    narrowedChannels_[c] = narrowed_.data() + c * static_cast<std::size_t>(maxFrames_);
                }
            } else {
                narrowed_.clear();
                narrowedChannels_.clear();
            }
            position_ = 0;
            hasTransport_ = false;
            activeNotes_ = 0;
            // Echoes of values reported before this activation are not waited for: the host may
            // never send them now, and a record left waiting could swallow its next real value.
            echoes_.clear();
            echoClock_ = 0;
            echoTimeout_ = static_cast<std::int64_t>(sampleRate_); // a second of processing
            active_ = true;
            return kResultOk;
        }
        if (active_) {
            instance_->deactivate();
            active_ = false;
            processing_ = false;
        }
        return kResultOk;
    }

    tresult PLUGIN_API setState(Steinberg::IBStream* state) override {
        if (state == nullptr) {
            return kInvalidArgument;
        }
        // The stream is the host's: read before the lock, and the rescan the load asks for is told after it.
        const processor::StateContext context = contextOf(state);
        const std::vector<std::byte> bytes = readAll(*state);
        if (bytes.empty()) {
            return kResultFalse;
        }
        bool loaded = false;
        {
            base::LockGuard lock(instance_->controlMutex());
            loaded = instance_->loadBytes(bytes, context).ok();
            if (loaded) {
                // The state the host set is a new starting point; the steps that led to the old one no
                // longer describe anything (docs/UNDO.md).
                clearEditorHistory();
            }
        }
        deliverToHost();
        return loaded ? kResultOk : kResultFalse;
    }

    tresult PLUGIN_API getState(Steinberg::IBStream* state) override {
        if (state == nullptr) {
            return kInvalidArgument;
        }
        // Saved under the lock, written to the host's stream after it.
        const processor::StateContext context = contextOf(state);
        std::vector<std::byte> bytes;
        {
            base::LockGuard lock(instance_->controlMutex());
            bytes = instance_->saveBytes(context);
        }
        return writeAll(*state, bytes) ? kResultOk : kResultFalse;
    }

    // ---- IAudioProcessor ----------------------------------------------------------------------------------
    tresult PLUGIN_API setBusArrangements(Vst::SpeakerArrangement* inputs, int32 numIns, Vst::SpeakerArrangement* outputs, int32 numOuts) override {
        const processor::Spec& spec = *definition_->spec;
        if (numIns != getBusCount(Vst::kAudio, Vst::kInput) || numOuts != getBusCount(Vst::kAudio, Vst::kOutput)) {
            return kResultFalse;
        }
        if (active_) {
            return kResultFalse; // only while inactive
        }
        std::vector<audio::ChannelLayout> proposal;
        proposal.reserve(spec.buses.size());
        std::uint32_t in = 0;
        std::uint32_t out = 0;
        for (const processor::BusSpec& bus : spec.buses) {
            if (bus.direction == processor::BusDirection::Input) {
                proposal.push_back(layoutOf(inputs[in++], bus));
            } else {
                proposal.push_back(layoutOf(outputs[out++], bus));
            }
        }
        std::vector<audio::ChannelLayout> counter(spec.buses.size());
        const processor::Negotiation result = processor::negotiate(spec, proposal, counter);
        if (result == processor::Negotiation::Rejected) {
            return kResultFalse;
        }
        layouts_ = result == processor::Negotiation::Accepted ? proposal : counter;
        return result == processor::Negotiation::Accepted ? kResultTrue : kResultFalse;
    }

    tresult PLUGIN_API getBusArrangement(Vst::BusDirection dir, int32 index, Vst::SpeakerArrangement& arr) override {
        const processor::BusDirection direction = dir == Vst::kInput ? processor::BusDirection::Input : processor::BusDirection::Output;
        std::uint32_t specIndex = 0;
        if (busAt(direction, index, &specIndex) == nullptr) {
            return kInvalidArgument;
        }
        arr = arrangementOf(layouts_[specIndex]);
        return kResultOk;
    }

    tresult PLUGIN_API canProcessSampleSize(int32 symbolicSampleSize) override {
        // Both, but they are not the same thing inside. Keel's engine is single-precision
        // throughout - every buffer, every kernel, every SIMD lane - so a 64-bit block is converted
        // to float on the way in and back to double on the way out, at the boundary and nowhere
        // else. That is what a host in 64-bit mode would otherwise do for us when we refused, so
        // it costs the same and loses nothing extra; what it buys is that the plugin works in a
        // host running a 64-bit chain instead of being excluded from one.
        return symbolicSampleSize == Vst::kSample32 || symbolicSampleSize == Vst::kSample64 ? kResultTrue : kResultFalse;
    }
    uint32 PLUGIN_API getLatencySamples() override { return instance_->latency(); }

    tresult PLUGIN_API setupProcessing(Vst::ProcessSetup& setup) override {
        if ((setup.symbolicSampleSize != Vst::kSample32 && setup.symbolicSampleSize != Vst::kSample64) ||
            setup.sampleRate <= 0.0 || setup.maxSamplesPerBlock <= 0) {
            return kResultFalse;
        }
        sampleRate_ = setup.sampleRate;
        wide_ = setup.symbolicSampleSize == Vst::kSample64;
        maxFrames_ = static_cast<std::uint32_t>(setup.maxSamplesPerBlock);
        renderMode_ = setup.processMode == Vst::kOffline ? processor::RenderMode::Offline : processor::RenderMode::Realtime;
        prefetch_ = setup.processMode == Vst::kPrefetch;
        return kResultOk;
    }

    tresult PLUGIN_API setProcessing(Steinberg::TBool state) override {
        if (!active_ && state != 0) {
            return kResultFalse;
        }
        processing_ = state != 0;
        return kResultOk;
    }

    tresult PLUGIN_API process(Vst::ProcessData& data) override;

    uint32 PLUGIN_API getTailSamples() override {
        const base::Frames tail = instance_->tail();
        if (tail == processor::kInfiniteTail) {
            return Vst::kInfiniteTail; // by name: the two values coincide today, and a Frames that grew would not
        }
        return tail == 0 ? Vst::kNoTail : tail;
    }

    // ---- IProcessContextRequirements -----------------------------------------------------------------------
    uint32 PLUGIN_API getProcessContextRequirements() override {
        return kNeedTempo | kNeedTimeSignature | kNeedProjectTimeMusic | kNeedBarPositionMusic | kNeedCycleMusic | kNeedTransportState |
               kNeedContinousTimeSamples;
    }

    // ---- IEditController ---------------------------------------------------------------------------------
    tresult PLUGIN_API setComponentState(Steinberg::IBStream*) override { return kResultOk; } // the same object holds it
    int32 PLUGIN_API getParameterCount() override {
        return static_cast<int32>(instance_->parameters().size() + midiValues_.size() + (programCount() > 0 ? 1 : 0));
    }

    tresult PLUGIN_API getParameterInfo(int32 paramIndex, Vst::ParameterInfo& info) override {
        const params::Table& table = instance_->parameters();
        if (paramIndex < 0) {
            return kInvalidArgument;
        }
        const auto index = static_cast<std::uint32_t>(paramIndex);
        std::memset(&info, 0, sizeof(info));
        if (index < table.size()) {
            const params::Spec& spec = table.at(index);
            info.id = tableParamId(spec.id.hash);
            toString128(spec.name, info.title);
            toString128(spec.shortName != nullptr && spec.shortName[0] != '\0' ? spec.shortName : spec.name, info.shortTitle);
            toString128(spec.unit, info.units);
            info.stepCount = stepCountOf(spec.mapping);
            info.defaultNormalizedValue = static_cast<double>(spec.mapping.toNormalized(params::defaultPlainSnapped(spec)));
            info.unitId = Vst::kRootUnitId;
            int32 flags = 0;
            if (params::hasFlag(spec, params::Automatable)) {
                flags |= Vst::ParameterInfo::kCanAutomate;
            }
            if (params::hasFlag(spec, params::Hidden)) {
                flags |= Vst::ParameterInfo::kIsHidden;
            }
            if (params::hasFlag(spec, params::BypassParameter)) {
                flags |= Vst::ParameterInfo::kIsBypass;
            }
            if (spec.mapping.kind == params::MappingKind::Enum) {
                flags |= Vst::ParameterInfo::kIsList;
            }
            info.flags = flags;
            return kResultOk;
        }
        const std::uint32_t midi = index - table.size();
        if (midi == midiValues_.size() && programCount() > 0) {
            // The program-change parameter: hosts show it as a preset list and automate it.
            info.id = programParamId();
            toString128("Preset", info.title);
            toString128("Preset", info.shortTitle);
            toString128("", info.units);
            info.stepCount = static_cast<int32>(programCount() - 1);
            info.defaultNormalizedValue = 0.0;
            info.unitId = Vst::kRootUnitId;
            info.flags = Vst::ParameterInfo::kCanAutomate | Vst::ParameterInfo::kIsList | Vst::ParameterInfo::kIsProgramChange;
            return kResultOk;
        }
        if (midi >= midiValues_.size()) {
            return kInvalidArgument;
        }
        const std::uint32_t bus = midi / kMidiParamsPerBus;
        const std::uint32_t channel = (midi % kMidiParamsPerBus) / kMidiControllers;
        const std::uint32_t controller = midi % kMidiControllers;
        info.id = midiParamId(bus, channel, controller);
        char title[64];
        if (controller == Vst::kPitchBend) {
            std::snprintf(title, sizeof(title), "MIDI pitch bend %u.%u", bus + 1, channel + 1);
        } else if (controller == Vst::kAfterTouch) {
            std::snprintf(title, sizeof(title), "MIDI aftertouch %u.%u", bus + 1, channel + 1);
        } else {
            std::snprintf(title, sizeof(title), "MIDI CC %u %u.%u", controller, bus + 1, channel + 1);
        }
        toString128(title, info.title);
        toString128(title, info.shortTitle);
        info.stepCount = 0;
        info.defaultNormalizedValue = controller == Vst::kPitchBend ? 0.5 : 0.0;
        info.unitId = Vst::kRootUnitId;
        info.flags = Vst::ParameterInfo::kIsHidden;
        return kResultOk;
    }

    tresult PLUGIN_API getParamStringByValue(Vst::ParamID id, Vst::ParamValue valueNormalized, Vst::String128 string) override {
        const std::uint32_t index = indexOf(id);
        char text[128];
        if (index != kNone) {
            const params::Spec& spec = instance_->parameters().at(index);
            const float plain = spec.mapping.toPlain(static_cast<float>(valueNormalized));
            if (instance_->bridge().format(index, plain, text, sizeof(text)) == 0) {
                std::snprintf(text, sizeof(text), "%g", static_cast<double>(plain));
            }
        } else if (isMidiParam(id)) {
            std::snprintf(text, sizeof(text), "%g", valueNormalized);
        } else if (programCount() > 0 && id == programParamId()) {
            const std::string_view name = definition_->factoryPresets()[programIndexOf(valueNormalized)].name;
            std::snprintf(text, sizeof(text), "%.*s", static_cast<int>(name.size()), name.data());
        } else {
            return kInvalidArgument;
        }
        toString128(text, string);
        return kResultOk;
    }

    tresult PLUGIN_API getParamValueByString(Vst::ParamID id, Vst::TChar* string, Vst::ParamValue& valueNormalized) override {
        if (string == nullptr) {
            return kInvalidArgument;
        }
        char text[256];
        fromString128(string, text, sizeof(text));
        const std::uint32_t index = indexOf(id);
        if (index != kNone) {
            float plain = 0.0f;
            if (!instance_->bridge().parse(index, text, plain)) {
                return kResultFalse;
            }
            valueNormalized = static_cast<double>(instance_->parameters().at(index).mapping.toNormalized(plain));
            return kResultOk;
        }
        if (isMidiParam(id)) {
            char* end = nullptr;
            const double value = std::strtod(text, &end);
            if (end == text) {
                return kResultFalse;
            }
            valueNormalized = std::clamp(value, 0.0, 1.0);
            return kResultOk;
        }
        if (programCount() > 0 && id == programParamId()) {
            const std::span<const presets::FactoryPreset> table = definition_->factoryPresets();
            for (std::size_t i = 0; i < table.size(); ++i) {
                if (table[i].name == text) {
                    valueNormalized = table.size() > 1 ? static_cast<double>(i) / static_cast<double>(table.size() - 1) : 0.0;
                    return kResultOk;
                }
            }
            return kResultFalse;
        }
        return kInvalidArgument;
    }

    Vst::ParamValue PLUGIN_API normalizedParamToPlain(Vst::ParamID id, Vst::ParamValue valueNormalized) override {
        const std::uint32_t index = indexOf(id);
        if (index == kNone) {
            return valueNormalized;
        }
        return static_cast<double>(instance_->parameters().at(index).mapping.toPlain(static_cast<float>(valueNormalized)));
    }

    Vst::ParamValue PLUGIN_API plainParamToNormalized(Vst::ParamID id, Vst::ParamValue plainValue) override {
        const std::uint32_t index = indexOf(id);
        if (index == kNone) {
            return plainValue;
        }
        return static_cast<double>(instance_->parameters().at(index).mapping.toNormalized(static_cast<float>(plainValue)));
    }

    Vst::ParamValue PLUGIN_API getParamNormalized(Vst::ParamID id) override {
        const std::uint32_t index = indexOf(id);
        if (index != kNone) {
            return static_cast<double>(instance_->parameters().at(index).mapping.toNormalized(instance_->bridge().get(index)));
        }
        const std::size_t midi = midiSlot(id);
        if (midi < midiValues_.size()) {
            return midiValues_[midi];
        }
        if (programCount() > 1 && id == programParamId()) {
            return static_cast<double>(program_) / static_cast<double>(programCount() - 1);
        }
        return 0.0;
    }

    tresult PLUGIN_API setParamNormalized(Vst::ParamID id, Vst::ParamValue value) override {
        const std::uint32_t index = indexOf(id);
        if (index != kNone) {
            // The host's value: stored as such (reported as a host edit, never queued back).
            {
                base::LockGuard lock(instance_->controlMutex());
                instance_->bridge().setFromHost(index, instance_->parameters().at(index).mapping.toPlain(static_cast<float>(std::clamp(value, 0.0, 1.0))));
            }
            deliverToHost();
            return kResultOk;
        }
        const std::size_t midi = midiSlot(id);
        if (midi < midiValues_.size()) {
            midiValues_[midi] = std::clamp(value, 0.0, 1.0);
            return kResultOk;
        }
        if (programCount() > 0 && id == programParamId()) {
            {
                base::LockGuard lock(instance_->controlMutex());
                applyProgramLocked(programIndexOf(value));
            }
            deliverToHost(); // the rescan the program's load asked for
            return kResultOk;
        }
        return kInvalidArgument;
    }

    tresult PLUGIN_API setComponentHandler(Vst::IComponentHandler* handler) override {
        if (handler_ != nullptr) {
            handler_->release();
            handler_ = nullptr;
        }
        if (handler2_ != nullptr) {
            handler2_->release();
            handler2_ = nullptr;
        }
        handler_ = handler;
        if (handler_ != nullptr) {
            handler_->addRef();
            void* h2 = nullptr;
            if (handler_->queryInterface(Vst::IComponentHandler2::iid, &h2) == kResultOk && h2 != nullptr) {
                handler2_ = static_cast<Vst::IComponentHandler2*>(h2);
            }
        }
        return kResultOk;
    }

    Steinberg::IPlugView* PLUGIN_API createView(Steinberg::FIDString name) override;

    // ---- IEditController2 ------------------------------------------------------------------------------
    tresult PLUGIN_API setKnobMode(Vst::KnobMode) override { return kResultOk; }
    tresult PLUGIN_API openHelp(Steinberg::TBool) override { return kResultFalse; }
    tresult PLUGIN_API openAboutBox(Steinberg::TBool) override { return kResultFalse; }

    // ---- IMidiMapping ------------------------------------------------------------------------------------
    tresult PLUGIN_API getMidiControllerAssignment(int32 busIndex, int16 channel, Vst::CtrlNumber midiControllerNumber, Vst::ParamID& id) override {
        if (busIndex < 0 || static_cast<std::uint32_t>(busIndex) >= noteInputs_ || channel < 0 || channel >= static_cast<int16>(kMidiChannels) ||
            midiControllerNumber < 0 || midiControllerNumber >= static_cast<Vst::CtrlNumber>(kMidiControllers)) {
            return kResultFalse;
        }
        id = midiParamId(static_cast<std::uint32_t>(busIndex), static_cast<std::uint32_t>(channel), static_cast<std::uint32_t>(midiControllerNumber));
        return kResultTrue;
    }

    // ---- INoteExpressionController ---------------------------------------------------------------------
    static constexpr Vst::NoteExpressionTypeID kExpressionTypes[] = {Vst::kTuningTypeID, Vst::kVolumeTypeID, Vst::kPanTypeID,
                                                                     Vst::kVibratoTypeID, Vst::kExpressionTypeID, Vst::kBrightnessTypeID};

    int32 PLUGIN_API getNoteExpressionCount(int32 busIndex, int16) override {
        return busIndex >= 0 && static_cast<std::uint32_t>(busIndex) < noteInputs_ ? static_cast<int32>(std::size(kExpressionTypes)) : 0;
    }

    tresult PLUGIN_API getNoteExpressionInfo(int32 busIndex, int16, int32 noteExpressionIndex, Vst::NoteExpressionTypeInfo& info) override {
        if (busIndex < 0 || static_cast<std::uint32_t>(busIndex) >= noteInputs_ || noteExpressionIndex < 0 ||
            static_cast<std::size_t>(noteExpressionIndex) >= std::size(kExpressionTypes)) {
            return kInvalidArgument;
        }
        std::memset(&info, 0, sizeof(info));
        info.typeId = kExpressionTypes[noteExpressionIndex];
        const char* title = "";
        const char* shortTitle = "";
        const char* units = "";
        double def = 0.0;
        int32 flags = Vst::NoteExpressionTypeInfo::kIsAbsolute;
        switch (info.typeId) {
        case Vst::kTuningTypeID:
            title = "Tuning";
            shortTitle = "Tun";
            units = "semitones";
            def = 0.5;
            flags |= Vst::NoteExpressionTypeInfo::kIsBipolar;
            break;
        case Vst::kVolumeTypeID:
            title = "Volume";
            shortTitle = "Vol";
            units = "dB";
            def = 0.25;
            break;
        case Vst::kPanTypeID:
            title = "Pan";
            shortTitle = "Pan";
            def = 0.5;
            flags |= Vst::NoteExpressionTypeInfo::kIsBipolar;
            break;
        case Vst::kVibratoTypeID:
            title = "Vibrato";
            shortTitle = "Vib";
            break;
        case Vst::kExpressionTypeID:
            title = "Expression";
            shortTitle = "Expr";
            break;
        default:
            title = "Brightness";
            shortTitle = "Brt";
            break;
        }
        toString128(title, info.title);
        toString128(shortTitle, info.shortTitle);
        toString128(units, info.units);
        info.unitId = -1;
        info.valueDesc.defaultValue = def;
        info.valueDesc.minimum = 0.0;
        info.valueDesc.maximum = 1.0;
        info.valueDesc.stepCount = 0;
        info.associatedParameterId = Vst::kNoParamId;
        info.flags = flags;
        return kResultOk;
    }

    tresult PLUGIN_API getNoteExpressionStringByValue(int32, int16, Vst::NoteExpressionTypeID id, Vst::NoteExpressionValue valueNormalized,
                                                      Vst::String128 string) override {
        char text[64];
        switch (id) {
        case Vst::kTuningTypeID:
            std::snprintf(text, sizeof(text), "%+.2f st", (valueNormalized - 0.5) * 240.0);
            break;
        case Vst::kVolumeTypeID:
            if (valueNormalized <= 0.0) {
                std::snprintf(text, sizeof(text), "-inf dB");
            } else {
                std::snprintf(text, sizeof(text), "%+.1f dB", 20.0 * std::log10(4.0 * valueNormalized));
            }
            break;
        case Vst::kPanTypeID:
            std::snprintf(text, sizeof(text), "%+.0f", (valueNormalized - 0.5) * 200.0);
            break;
        default:
            std::snprintf(text, sizeof(text), "%.0f %%", valueNormalized * 100.0);
            break;
        }
        toString128(text, string);
        return kResultOk;
    }

    tresult PLUGIN_API getNoteExpressionValueByString(int32, int16, Vst::NoteExpressionTypeID id, const Vst::TChar* string,
                                                      Vst::NoteExpressionValue& valueNormalized) override {
        if (string == nullptr) {
            return kInvalidArgument;
        }
        char text[128];
        fromString128(string, text, sizeof(text));
        char* end = nullptr;
        const double value = std::strtod(text, &end);
        if (end == text) {
            return kResultFalse;
        }
        switch (id) {
        case Vst::kTuningTypeID: valueNormalized = std::clamp(value / 240.0 + 0.5, 0.0, 1.0); break;
        case Vst::kVolumeTypeID: valueNormalized = std::clamp(std::pow(10.0, value / 20.0) / 4.0, 0.0, 1.0); break;
        case Vst::kPanTypeID: valueNormalized = std::clamp(value / 200.0 + 0.5, 0.0, 1.0); break;
        default: valueNormalized = std::clamp(value / 100.0, 0.0, 1.0); break;
        }
        return kResultOk;
    }

    // ---- INoteExpressionPhysicalUIMapping ---------------------------------------------------------------
    tresult PLUGIN_API getPhysicalUIMapping(int32 busIndex, int16, Vst::PhysicalUIMapList& list) override {
        if (busIndex < 0 || static_cast<std::uint32_t>(busIndex) >= noteInputs_ || list.map == nullptr) {
            return kResultFalse;
        }
        for (uint32 i = 0; i < list.count; ++i) {
            Vst::PhysicalUIMap& entry = list.map[i];
            switch (entry.physicalUITypeID) {
            case Vst::kPUIXMovement: entry.noteExpressionTypeID = Vst::kTuningTypeID; break;
            case Vst::kPUIYMovement: entry.noteExpressionTypeID = Vst::kBrightnessTypeID; break;
            case Vst::kPUIPressure: entry.noteExpressionTypeID = Vst::kExpressionTypeID; break;
            default: entry.noteExpressionTypeID = Vst::kInvalidTypeID; break;
            }
        }
        return kResultTrue;
    }

    // ---- IUnitInfo (one root unit; the factory presets are its program list) --------------------------------
    int32 PLUGIN_API getUnitCount() override { return 1; }
    tresult PLUGIN_API getUnitInfo(int32 unitIndex, Vst::UnitInfo& info) override {
        if (unitIndex != 0) {
            return kInvalidArgument;
        }
        info.id = Vst::kRootUnitId;
        info.parentUnitId = Vst::kNoParentUnitId;
        toString128("Root", info.name);
        info.programListId = programCount() > 0 ? kProgramListId : Vst::kNoProgramListId;
        return kResultOk;
    }
    int32 PLUGIN_API getProgramListCount() override { return programCount() > 0 ? 1 : 0; }
    tresult PLUGIN_API getProgramListInfo(int32 listIndex, Vst::ProgramListInfo& info) override {
        if (listIndex != 0 || programCount() == 0) {
            return kResultFalse;
        }
        info.id = kProgramListId;
        toString128("Factory presets", info.name);
        info.programCount = static_cast<int32>(programCount());
        return kResultOk;
    }
    tresult PLUGIN_API getProgramName(Vst::ProgramListID listId, int32 programIndex, Vst::String128 name) override {
        if (listId != kProgramListId || programIndex < 0 || static_cast<std::size_t>(programIndex) >= programCount()) {
            return kResultFalse;
        }
        const std::string text(definition_->factoryPresets()[static_cast<std::size_t>(programIndex)].name);
        toString128(text.c_str(), name);
        return kResultOk;
    }
    tresult PLUGIN_API getProgramInfo(Vst::ProgramListID listId, int32 programIndex, Vst::CString attributeId,
                                      Vst::String128 attributeValue) override {
        if (listId != kProgramListId || programIndex < 0 || static_cast<std::size_t>(programIndex) >= programCount() ||
            attributeId == nullptr || attributeValue == nullptr) {
            return kResultFalse;
        }
        const presets::FactoryPreset& preset = definition_->factoryPresets()[static_cast<std::size_t>(programIndex)];
        const std::string_view attribute(attributeId);
        // Only what is genuinely recorded. A host asking a preset for its musical style, when no
        // preset here ever declared one, is told nothing rather than told something plausible.
        if (attribute == Vst::PresetAttributes::kName) {
            toString128(std::string(preset.name).c_str(), attributeValue);
            return kResultOk;
        }
        if (attribute == Vst::PresetAttributes::kInstrument) {
            // What the preset IS, which lives in its envelope's tags: "Factory" says where a preset
            // came from, not what it is, and presets::categoryOf is the rule that knows the
            // difference. A preset with nothing to say gets no answer.
            const base::Result<presets::Decoded> decoded = presets::decode(preset.bytes);
            const std::string category = decoded.ok() ? presets::categoryOf(decoded.value().meta.tags, preset.category)
                                                      : presets::categoryOf({}, preset.category);
            if (category.empty()) {
                return kResultFalse;
            }
            toString128(category.c_str(), attributeValue);
            return kResultOk;
        }
        if (attribute == Vst::PresetAttributes::kPlugInName) {
            toString128(definition_->spec->name, attributeValue);
            return kResultOk;
        }
        if (attribute == Vst::PresetAttributes::kPlugInCategory) {
            toString128(definition_->subCategories.c_str(), attributeValue);
            return kResultOk;
        }
        return kResultFalse;
    }
    tresult PLUGIN_API hasProgramPitchNames(Vst::ProgramListID, int32) override { return kResultFalse; }
    tresult PLUGIN_API getProgramPitchName(Vst::ProgramListID, int32, int16, Vst::String128) override { return kResultFalse; }
    Vst::UnitID PLUGIN_API getSelectedUnit() override { return Vst::kRootUnitId; }
    tresult PLUGIN_API selectUnit(Vst::UnitID unitId) override { return unitId == Vst::kRootUnitId ? kResultOk : kResultFalse; }
    tresult PLUGIN_API getUnitByBus(Vst::MediaType, Vst::BusDirection, int32, int32, Vst::UnitID& unitId) override {
        unitId = Vst::kRootUnitId;
        return kResultOk;
    }
    tresult PLUGIN_API setUnitProgramData(int32, int32, Steinberg::IBStream*) override { return kNotImplemented; }

    // ---- IProgramListData (a program's own state, so a host can keep or export one) --------------------------
    tresult PLUGIN_API programDataSupported(Vst::ProgramListID listId) override {
        return listId == kProgramListId && programCount() > 0 ? kResultTrue : kResultFalse;
    }
    /// The program's state, in the same form `IComponent::setState` reads: a host can store a
    /// factory program in its project, or write it out as a .vstpreset, without loading it first.
    tresult PLUGIN_API getProgramData(Vst::ProgramListID listId, int32 programIndex, Steinberg::IBStream* data) override {
        if (listId != kProgramListId || programIndex < 0 || static_cast<std::size_t>(programIndex) >= programCount() ||
            data == nullptr) {
            return kInvalidArgument;
        }
        return writeAll(*data, definition_->factoryPresets()[static_cast<std::size_t>(programIndex)].bytes) ? kResultOk
                                                                                                           : kResultFalse;
    }
    /// Refused, and deliberately. A factory program lives in the binary; there is nowhere to put a
    /// replacement, and a host told one had been stored would find the old program at the next load.
    /// A person's own version of a preset is a user preset, which is the preset library's business.
    tresult PLUGIN_API setProgramData(Vst::ProgramListID, int32, Steinberg::IBStream*) override { return kNotImplemented; }

    // ---- programs (the factory presets) --------------------------------------------------------------------
    [[nodiscard]] std::size_t programCount() const noexcept {
        return definition_->factoryPresets != nullptr ? definition_->factoryPresets().size() : 0;
    }
    [[nodiscard]] Vst::ParamID programParamId() const noexcept {
        Vst::ParamID id = kProgramParamBase;
        while (indexOf(id) != kNone) {
            --id;
        }
        return id;
    }
    [[nodiscard]] std::size_t programIndexOf(double normalized) const noexcept {
        const std::size_t count = programCount();
        if (count <= 1) {
            return 0;
        }
        const double scaled = std::clamp(normalized, 0.0, 1.0) * static_cast<double>(count - 1);
        return std::min<std::size_t>(static_cast<std::size_t>(scaled + 0.5), count - 1);
    }
    /// Loads a factory preset as the program (control mutex held): the instance tells the host to
    /// rescan the values, as after any preset load.
    /// A model that keeps its programs per engine version is recalled the program of the version its state plays
    /// on, so an older project keeps its engine when its host recalls a program by number (ADR-0054).
    void applyProgramLocked(std::size_t index) noexcept {
        if (index >= programCount()) {
            return;
        }
        const presets::FactoryPreset* program = presets::programOnEngine(
            definition_->factoryPresets, definition_->factoryPresetsOnEngine, instance_->engine(), index);
        if (program != nullptr && presets::loadBytes(*instance_, program->bytes).ok()) {
            program_ = static_cast<std::uint32_t>(index);
        }
    }
    void applyPendingProgram() noexcept {
        const std::int32_t pending = pendingProgram_.exchange(-1, std::memory_order_acq_rel);
        if (pending >= 0) {
            applyProgramLocked(static_cast<std::size_t>(pending));
        }
    }

    // ---- main-thread work -----------------------------------------------------------------------------------
    /// What the host's UI thread runs for this object, editor or none (main_thread.hpp): the model's
    /// own Control work (Model::serviceControl), a program change the host automated and edits to the
    /// host - the model's among them, in the same tick - then a latency the model reported. The edits
    /// are owed under the lock and told after it, and the latency is reported with no lock held, since
    /// it calls restartComponent and a host may deactivate and reactivate the plug-in from inside that
    /// call. The lock is tried, never waited for: while a thread of the host's holds it (a getState
    /// that takes a while) the tick skips its locked work, and the next tick does it; and a host that
    /// pumps its message loop inside a call made below runs this again on this thread, where the lock
    /// is free and deliverToHost declines to start a second delivery inside the first.
    void serviceMainThread() noexcept override {
        {
            const TryLock lock(instance_->controlMutex());
            if (lock) {
                instance_->serviceControl();
                drainEditsToHost();
            }
        }
        deliverToHost();
        instance_->service();
        // The process thread's realtime log records reach the log here, on the one thread that drains
        // them - a block's dropped events among them. Nothing drained them before 2026-09-27.
        context_.log().drain(nrt_);
    }

    // ---- edits to the host (main thread) --------------------------------------------------------------------
    /// The edits the bridge holds, owed to the host in their order (control mutex held). With no handler
    /// to tell they are dropped, as they always were.
    void drainEditsToHost() noexcept {
        applyPendingProgram();
        if (handler_ == nullptr) {
            static_cast<void>(instance_->bridge().drainEdits([](const params::EditEvent&) noexcept {}));
            return;
        }
        const params::Table& table = instance_->parameters();
        instance_->bridge().drainEdits([&](const params::EditEvent& edit) noexcept {
            if (edit.param >= table.size()) {
                return;
            }
            const params::Spec& spec = table.at(edit.param);
            const Vst::ParamID id = tableParamId(spec.id.hash);
            switch (edit.kind) {
            case params::EditEvent::Kind::GestureBegin: owe(HostCall{HostCall::Kind::Begin, id, 0.0, 0}); break;
            case params::EditEvent::Kind::Value: {
                // Recorded BEFORE the host hears it, so the record is there when its echo arrives.
                const float normalized = spec.mapping.toNormalized(edit.plain);
                echoes_.sent(edit.param, normalized);
                owe(HostCall{HostCall::Kind::Value, id, static_cast<double>(normalized), 0});
                break;
            }
            case params::EditEvent::Kind::GestureEnd: owe(HostCall{HostCall::Kind::End, id, 0.0, 0}); break;
            }
        });
    }

    /// Tells the host what it is owed (owed_): the edits and restarts in the order they were owed, then
    /// a dirty state, then the last size the editor asked for. Only on the host's UI thread, the one that
    /// initialised this object (any thread before then), and only with the control mutex free; elsewhere
    /// it does nothing and the UI thread's next tick delivers. Never re-entered: what is owed during a
    /// delivery - a host that pumps, sets a value or reactivates inside a call - is told by the same
    /// delivery, after what it is telling now. Each call goes to the handler the host has set at that
    /// moment, held for the call, and this object is held across the whole, since a host may let go of
    /// either from inside a call.
    void deliverToHost() noexcept {
        const base::ThreadId ui = uiThread_.load(std::memory_order_acquire);
        if ((ui != 0 && ui != base::currentThreadId()) || (instance_ != nullptr && instance_->controlMutex().heldByThisThread())) {
            return;
        }
        if (inDelivery_.exchange(true, std::memory_order_acq_rel)) {
            return;
        }
        retain();
        for (;;) {
            bool dirty = false;
            bool resize = false;
            std::uint32_t width = 0;
            std::uint32_t height = 0;
            {
                base::LockGuard owedLock(owedMutex_);
                batch_.swap(owed_); // owed_ takes the empty vector, and its capacity
                dirty = std::exchange(owedDirty_, false);
                resize = std::exchange(owedResize_, false);
                width = owedWidth_;
                height = owedHeight_;
            }
            if (batch_.empty() && !dirty && !resize) {
                break;
            }
            for (const HostCall& call : batch_) {
                Vst::IComponentHandler* const handler = handler_;
                if (handler == nullptr) {
                    break; // the host let go of it inside an earlier call: the rest is nobody's
                }
                handler->addRef();
                switch (call.kind) {
                case HostCall::Kind::Begin: handler->beginEdit(call.id); break;
                case HostCall::Kind::Value: handler->performEdit(call.id, call.value); break;
                case HostCall::Kind::End: handler->endEdit(call.id); break;
                case HostCall::Kind::Restart: handler->restartComponent(call.flags); break;
                }
                handler->release();
            }
            batch_.clear();
            if (Vst::IComponentHandler2* const marker = handler2_; dirty && marker != nullptr) {
                marker->addRef();
                marker->setDirty(1);
                marker->release();
            }
            if (resize) {
                resizeRequested(width, height);
            }
        }
        inDelivery_.store(false, std::memory_order_release);
        drop(); // last: the host may have let go of this object inside a call
    }

private:
    friend struct Gui;
    friend class PlugView;

    /// A call the host is owed (deliverToHost): an edit, or a restartComponent with its flags.
    struct HostCall {
        enum class Kind : std::uint8_t { Begin, Value, End, Restart };
        Kind kind;
        Vst::ParamID id;       ///< an edit's parameter
        Vst::ParamValue value; ///< a Value's normalized value
        int32 flags;           ///< a Restart's flags
    };

    // ---- host link -----------------------------------------------------------------------------------------
    /// Every request is owed, then delivered at once where deliverToHost can (the UI thread, no lock held,
    /// no delivery under way) and otherwise by the delivery or tick that comes next.
    struct Link final : processor::HostLink {
        explicit Link(Plugin& owner) noexcept : owner_(&owner) {}
        void requestRestart() noexcept override { owner_->restart(Vst::kIoChanged | Vst::kLatencyChanged); }
        void latencyChanged(base::Frames) noexcept override { owner_->restart(Vst::kLatencyChanged); }
        void tailChanged(base::Frames) noexcept override {}
        void requestParameterRescan(std::uint32_t flags) noexcept override { owner_->restart(restartFlagsOf(flags)); }
        void stateDirty() noexcept override {
            {
                base::LockGuard owedLock(owner_->owedMutex_);
                owner_->owedDirty_ = true;
            }
            owner_->deliverToHost();
        }
        void requestMainThreadCallback() noexcept override {}
        void requestFlush() noexcept override {}
        void requestResize(std::uint32_t width, std::uint32_t height) noexcept override {
            {
                base::LockGuard owedLock(owner_->owedMutex_);
                owner_->owedResize_ = true;
                owner_->owedWidth_ = width;
                owner_->owedHeight_ = height;
            }
            owner_->deliverToHost();
        }

    private:
        Plugin* owner_;
    };

    /// A call owed after what is owed already; a restart that follows another merges with it. The owed
    /// list's lock is held for this alone.
    void owe(const HostCall& call) noexcept {
        base::LockGuard owedLock(owedMutex_);
        if (call.kind == HostCall::Kind::Restart && !owed_.empty() && owed_.back().kind == HostCall::Kind::Restart) {
            owed_.back().flags |= call.flags;
        } else {
            owed_.push_back(call);
        }
    }
    void restart(int32 flags) noexcept {
        owe(HostCall{HostCall::Kind::Restart, 0, 0.0, flags});
        deliverToHost();
    }
    void resizeRequested(std::uint32_t width, std::uint32_t height) noexcept;
    /// Forgets the editor's undo history; the host set a state that is a new starting point.
    void clearEditorHistory() noexcept;

    // ---- lookups -------------------------------------------------------------------------------------------
    [[nodiscard]] std::uint32_t indexOf(Vst::ParamID id) const noexcept {
        std::size_t low = 0;
        std::size_t high = ids_.size();
        while (low < high) {
            const std::size_t mid = (low + high) / 2;
            if (ids_[mid].first < id) {
                low = mid + 1;
            } else if (ids_[mid].first > id) {
                high = mid;
            } else {
                return ids_[mid].second;
            }
        }
        return kNone;
    }
    [[nodiscard]] bool isMidiParam(Vst::ParamID id) const noexcept { return midiSlot(id) < midiValues_.size(); }
    [[nodiscard]] std::size_t midiSlot(Vst::ParamID id) const noexcept {
        return id >= kMidiParamBase ? static_cast<std::size_t>(id - kMidiParamBase) : midiValues_.size();
    }
    [[nodiscard]] static int32 stepCountOf(const params::Mapping& mapping) noexcept {
        switch (mapping.kind) {
        case params::MappingKind::Bool: return Vst::kStepCountToggle;
        case params::MappingKind::Discrete:
        case params::MappingKind::Enum: return mapping.steps > 1 ? mapping.steps - 1 : Vst::kStepCountContinuous;
        default: return Vst::kStepCountContinuous;
        }
    }
    [[nodiscard]] const processor::BusSpec* busAt(processor::BusDirection direction, int32 index, std::uint32_t* specIndex) const noexcept {
        if (index < 0) {
            return nullptr;
        }
        std::uint32_t seen = 0;
        const processor::Spec& spec = *definition_->spec;
        for (std::uint32_t i = 0; i < spec.buses.size(); ++i) {
            if (spec.buses[i].direction != direction) {
                continue;
            }
            if (seen == static_cast<std::uint32_t>(index)) {
                if (specIndex != nullptr) {
                    *specIndex = i;
                }
                return &spec.buses[i];
            }
            ++seen;
        }
        return nullptr;
    }

    // ---- active notes (for controller-to-expression synthesis) ---------------------------------------------
    struct ActiveNote {
        std::int32_t id;
        std::int16_t port;
        std::int16_t channel;
        std::int16_t key;
        base::Frames startFrame; ///< within the current block; 0 for notes already sounding
    };
    void noteStarted(const events::NoteId& note, base::Frames frame) noexcept {
        if (activeNotes_ >= kMaxActiveNotes) {
            std::memmove(&notes_[0], &notes_[1], sizeof(ActiveNote) * (kMaxActiveNotes - 1));
            --activeNotes_;
        }
        notes_[activeNotes_++] = ActiveNote{note.id, note.port, note.channel, note.key, frame};
    }
    /// A note starts under whatever bend and pressure its channel holds (keel/events/mpe.hpp: "A note on a
    /// member channel starts with the channel's current bend as its initial tuning"). The values set in an
    /// earlier block live in midiValues_ and reach no note that starts now, so they are delivered at the note's
    /// frame, after its note on; only a value away from its default is sent, so a note under no bend carries
    /// the events it always did. A value set earlier in this block arrives through expressForChannel, which
    /// runs after the events are translated and delivers it at this note's frame too, after this one, so it
    /// wins. Until 2026-09-27 neither happened: asked by Velocity Magnet (their K-4).
    /// Whether note input port `port` takes a channel's bend and pressure as raw MIDI 1.0 only (ADR-0055).
    [[nodiscard]] bool rawOnly(std::int32_t port) const noexcept {
        return port >= 0 && static_cast<std::size_t>(port) < rawOnly_.size() && rawOnly_[static_cast<std::size_t>(port)] != 0u;
    }
    /// The semitones a full channel bend is on port `port`, as a per-note tuning (ADR-0055).
    [[nodiscard]] double bendRange(std::int32_t port) const noexcept {
        return port >= 0 && static_cast<std::size_t>(port) < bendRange_.size()
                   ? static_cast<double>(bendRange_[static_cast<std::size_t>(port)])
                   : static_cast<double>(events::midi1::kDefaultBendRange);
    }
    void startExpressions(const events::NoteId& note, base::Frames frame) noexcept {
        if (note.port < 0 || note.channel < 0 || static_cast<std::uint32_t>(note.channel) >= kMidiChannels) {
            return;
        }
        if (rawOnly(note.port)) {
            return; // the port took the raw messages when they came, and nothing is made from them
        }
        const std::size_t base = static_cast<std::size_t>(note.port) * kMidiParamsPerBus +
                                 static_cast<std::size_t>(note.channel) * kMidiControllers;
        if (base + kMidiControllers > midiValues_.size()) {
            return;
        }
        const double bend = midiValues_[base + Vst::kPitchBend];
        if (bend != 0.5) {
            static_cast<void>(eventsIn_.push(events::Event::makeExpression(
                frame, note, events::ExpressionKind::Tuning, (bend * 2.0 - 1.0) * bendRange(note.port))));
        }
        const double pressure = midiValues_[base + Vst::kAfterTouch];
        if (pressure != 0.0) {
            static_cast<void>(eventsIn_.push(events::Event::makeExpression(frame, note, events::ExpressionKind::Pressure, pressure)));
        }
    }
    void beginBlockNotes() noexcept {
        for (std::uint32_t i = 0; i < activeNotes_; ++i) {
            notes_[i].startFrame = 0;
        }
    }
    void noteEnded(const events::NoteId& note) noexcept {
        for (std::uint32_t i = 0; i < activeNotes_; ++i) {
            const ActiveNote& n = notes_[i];
            const bool same = (note.id != events::NoteId::kAny && note.id == n.id) ||
                              (note.id == events::NoteId::kAny && n.port == note.port && n.channel == note.channel && n.key == note.key);
            if (same) {
                std::memmove(&notes_[i], &notes_[i + 1], sizeof(ActiveNote) * (activeNotes_ - i - 1));
                --activeNotes_;
                return;
            }
        }
    }
    void expressForChannel(std::int16_t port, std::int16_t channel, events::ExpressionKind kind, double value, base::Frames frame) noexcept {
        for (std::uint32_t i = 0; i < activeNotes_; ++i) {
            const ActiveNote& n = notes_[i];
            if (n.port == port && n.channel == channel) {
                events::NoteId id;
                id.id = n.id;
                id.port = n.port;
                id.channel = n.channel;
                id.key = n.key;
                // A note that starts later in this block starts under this value: it arrives at the note's own
                // frame, after its note on and after startExpressions, and a later value before that frame is
                // pushed after this one at the same frame and wins. Before 2026-09-27 such a note got nothing.
                const base::Frames at = n.startFrame <= frame ? frame : n.startFrame;
                static_cast<void>(eventsIn_.push(events::Event::makeExpression(at, id, kind, value)));
            }
        }
    }

    /// Audio thread: one realtime log line whenever a block lost what the host sent - more events than
    /// the stream holds, or more automation points than the inbox holds. Both count their own drops and
    /// neither says so; the main thread writes the line to the log (RS-2: nothing is formatted here).
    void reportDrops(rt::RtLog& log) noexcept KEEL_RT {
        const std::uint64_t events = eventsIn_.dropped();
        if (events > eventsDroppedSeen_) {
            log.log(base::LogLevel::Warning,
                    "vst3: a block brought more host events than the event stream holds; a = dropped "
                    "in this block, b = dropped since the plug-in was created",
                    static_cast<std::int64_t>(events - eventsDroppedSeen_), static_cast<std::int64_t>(events));
        }
        eventsDroppedSeen_ = events;
        const std::uint64_t automation = instance_->automation().dropped();
        if (automation > automationDroppedSeen_) {
            log.log(base::LogLevel::Warning,
                    "vst3: a block brought more automation points than the inbox holds; a = dropped "
                    "in this block, b = dropped since the plug-in was created",
                    static_cast<std::int64_t>(automation - automationDroppedSeen_),
                    static_cast<std::int64_t>(automation));
        }
        automationDroppedSeen_ = automation;
    }

    // ---- translation ------------------------------------------------------------------------------------
    void translateParameterChanges(Vst::IParameterChanges* changes, std::uint32_t frames) noexcept;
    void translateEventsIn(Vst::IEventList* events, std::uint32_t frames) noexcept;
    void translateEventsOut(Vst::IEventList* events, std::uint32_t frames) noexcept;

    const Definition* definition_;
    base::NonRealtime nrt_;
    Link link_;
    std::unique_ptr<processor::Instance> instance_;
    rt::RealtimeThreadContext context_;
    events::Stream eventsIn_;
    events::Stream eventsOut_;
    std::vector<std::pair<Vst::ParamID, std::uint32_t>> ids_; ///< (param id, table index), sorted
    std::vector<double> midiValues_;                          ///< hidden MIDI controller parameters, normalized
    std::uint64_t eventsDroppedSeen_ = 0;     ///< audio thread: the stream's drop count at the last report
    std::uint64_t automationDroppedSeen_ = 0; ///< audio thread: the automation inbox's, likewise
    std::uint32_t program_ = 0;                               ///< the factory preset last applied as the program
    std::atomic<std::int32_t> pendingProgram_{-1};            ///< a program change from automation, applied on the main thread
    std::vector<audio::ChannelLayout> layouts_;               ///< current layout per spec bus
    std::vector<bool> busActive_;
    std::vector<processor::BusConfig> busConfigs_;
    std::vector<processor::InputBus> inputs_;
    std::vector<processor::OutputBus> outputs_;
    ActiveNote notes_[kMaxActiveNotes]{};
    std::uint32_t activeNotes_ = 0;
    events::Transport transport_{};
    bool hasTransport_ = false;
    double sampleRate_ = 0.0;
    std::uint32_t maxFrames_ = 0;
    /// The single-precision block a 64-bit host's audio is converted through, one contiguous run
    /// per channel, and the pointers into it the buses are given.
    std::vector<float> narrowed_;
    std::vector<float*> narrowedChannels_;
    bool wide_ = false; ///< the host asked for 64-bit samples
    base::SamplePosition position_ = 0;
    /// The host's echoes of reported values (echo_filter.hpp), timed by frames processed since the
    /// last activation: the host's own positions can jump.
    detail::EchoFilter echoes_;
    std::int64_t echoClock_ = 0;
    std::int64_t echoTimeout_ = 0;
    processor::RenderMode renderMode_ = processor::RenderMode::Realtime;
    bool prefetch_ = false;
    bool active_ = false;
    bool processing_ = false;
    bool rawMidi_ = false;
    /// Per note input port (ADR-0055): whether its channel bend and pressure arrive raw only, and the range of
    /// the per-note tuning made from a channel bend otherwise.
    std::vector<std::uint8_t> rawOnly_;
    std::vector<float> bendRange_;
    std::uint32_t noteInputs_ = 0;
    std::uint32_t noteOutputs_ = 0;
    int initialized_ = 0;
    char hostName_[128] = {};
    Vst::IComponentHandler* handler_ = nullptr;
    Vst::IComponentHandler2* handler2_ = nullptr;

    /// Guards what is owed, and nothing else: taken alone, or inside the control mutex, never around a
    /// call into the host or the control mutex.
    base::Mutex owedMutex_;
    std::vector<HostCall> owed_;
    bool owedDirty_ = false;
    bool owedResize_ = false; ///< the editor asked for owedWidth_ x owedHeight_ (dips)
    std::uint32_t owedWidth_ = 0;
    std::uint32_t owedHeight_ = 0;
    std::vector<HostCall> batch_;          ///< what the delivery under way is telling; the delivering thread's
    std::atomic<bool> inDelivery_{false};  ///< a delivery is under way
    std::atomic<base::ThreadId> uiThread_{0}; ///< the thread of the first initialize(): the host's UI thread
#if KEEL_HAS_UI
    class PlugView* view_ = nullptr; ///< the open view, for resize requests (not owned)
#endif
};
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

// ---- processing ------------------------------------------------------------------------------------------

void Plugin::translateParameterChanges(Vst::IParameterChanges* changes, std::uint32_t frames) noexcept {
    if (changes == nullptr) {
        return;
    }
    const int32 count = changes->getParameterCount();
    for (int32 i = 0; i < count; ++i) {
        Vst::IParamValueQueue* queue = changes->getParameterData(i);
        if (queue == nullptr) {
            continue;
        }
        const Vst::ParamID id = queue->getParameterId();
        const std::uint32_t index = indexOf(id);
        const std::size_t midi = index == kNone ? midiSlot(id) : midiValues_.size();
        if (index == kNone && midi >= midiValues_.size()) {
            if (programCount() > 0 && id == programParamId() && queue->getPointCount() > 0) {
                // A program change by automation: applied on the main thread (loading a preset allocates).
                int32 offset = 0;
                Vst::ParamValue value = 0.0;
                if (queue->getPoint(queue->getPointCount() - 1, offset, value) == kResultOk) {
                    pendingProgram_.store(static_cast<std::int32_t>(programIndexOf(value)), std::memory_order_release);
                }
            }
            continue;
        }
        const int32 points = queue->getPointCount();
        for (int32 p = 0; p < points; ++p) {
            int32 offset = 0;
            Vst::ParamValue value = 0.0;
            if (queue->getPoint(p, offset, value) != kResultOk) {
                continue;
            }
            const base::Frames frame = frames == 0 ? base::Frames{0} : std::min<base::Frames>(static_cast<base::Frames>(std::max(offset, 0)), frames - 1);
            const double normalized = std::clamp(value, 0.0, 1.0);
            if (index != kNone && echoes_.isEcho(index, static_cast<float>(normalized), echoClock_)) {
                continue; // what the plug-in itself reported, coming back: it is already in force
            }
            if (index != kNone) {
                params::AutomationPoint point;
                point.frame = frame;
                point.param = index;
                point.value = instance_->parameters().at(index).mapping.toPlain(static_cast<float>(normalized));
                point.kind = params::PointKind::Value;
                static_cast<void>(instance_->automation().push(point));
                continue;
            }
            // A MIDI controller parameter: the host turned a MIDI message into a parameter change.
            midiValues_[midi] = normalized;
            const std::uint32_t bus = static_cast<std::uint32_t>(midi / kMidiParamsPerBus);
            const auto channel = static_cast<std::uint8_t>((midi % kMidiParamsPerBus) / kMidiControllers);
            const std::uint32_t controller = static_cast<std::uint32_t>(midi % kMidiControllers);
            const auto port = static_cast<std::uint16_t>(bus);
            if (controller == Vst::kPitchBend) {
                const auto bend = static_cast<std::uint16_t>(std::lround(normalized * 16383.0));
                if (rawMidi_) {
                    static_cast<void>(eventsIn_.push(events::Event::makeMidi1(frame, static_cast<std::uint8_t>(0xE0 | channel),
                                                                              static_cast<std::uint8_t>(bend & 0x7F), static_cast<std::uint8_t>(bend >> 7), 3, port)));
                }
                if (!rawOnly(static_cast<std::int32_t>(port))) {
                    expressForChannel(static_cast<std::int16_t>(port), channel, events::ExpressionKind::Tuning,
                                      (normalized * 2.0 - 1.0) * bendRange(static_cast<std::int32_t>(port)), frame);
                }
            } else if (controller == Vst::kAfterTouch) {
                if (rawMidi_) {
                    static_cast<void>(eventsIn_.push(events::Event::makeMidi1(frame, static_cast<std::uint8_t>(0xD0 | channel),
                                                                              static_cast<std::uint8_t>(std::lround(normalized * 127.0)), 0, 2, port)));
                }
                if (!rawOnly(static_cast<std::int32_t>(port))) {
                    expressForChannel(static_cast<std::int16_t>(port), channel, events::ExpressionKind::Pressure, normalized, frame);
                }
            } else if (rawMidi_) {
                static_cast<void>(eventsIn_.push(events::Event::makeMidi1(frame, static_cast<std::uint8_t>(0xB0 | channel),
                                                                          static_cast<std::uint8_t>(controller), static_cast<std::uint8_t>(std::lround(normalized * 127.0)), 3, port)));
            }
        }
    }
}

void Plugin::translateEventsIn(Vst::IEventList* events, std::uint32_t frames) noexcept {
    if (events == nullptr) {
        return;
    }
    const int32 count = events->getEventCount();
    for (int32 i = 0; i < count; ++i) {
        Vst::Event e{};
        if (events->getEvent(i, e) != kResultOk) {
            continue;
        }
        const base::Frames frame = frames == 0 ? base::Frames{0} : std::min<base::Frames>(static_cast<base::Frames>(std::max(e.sampleOffset, 0)), frames - 1);
        const auto port = static_cast<std::int16_t>(std::max(e.busIndex, 0));
        switch (e.type) {
        case Vst::Event::kNoteOnEvent: {
            events::NoteId id;
            id.id = e.noteOn.noteId;
            id.port = port;
            id.channel = e.noteOn.channel;
            id.key = e.noteOn.pitch;
            noteStarted(id, frame);
            static_cast<void>(eventsIn_.push(events::Event::makeNoteOn(frame, id, e.noteOn.velocity, e.noteOn.tuning / 100.0f,
                                                                      e.noteOn.length > 0 ? static_cast<base::Frames>(e.noteOn.length) : 0)));
            startExpressions(id, frame);
            break;
        }
        case Vst::Event::kNoteOffEvent: {
            events::NoteId id;
            id.id = e.noteOff.noteId;
            id.port = port;
            id.channel = e.noteOff.channel;
            id.key = e.noteOff.pitch;
            noteEnded(id);
            static_cast<void>(eventsIn_.push(events::Event::makeNoteOff(frame, id, e.noteOff.velocity)));
            break;
        }
        case Vst::Event::kPolyPressureEvent: {
            events::NoteId id;
            id.id = e.polyPressure.noteId;
            id.port = port;
            id.channel = e.polyPressure.channel;
            id.key = e.polyPressure.pitch;
            static_cast<void>(eventsIn_.push(events::Event::makeExpression(frame, id, events::ExpressionKind::Pressure, static_cast<double>(e.polyPressure.pressure))));
            break;
        }
        case Vst::Event::kNoteExpressionValueEvent: {
            bool known = false;
            const events::ExpressionKind kind = expressionKindOf(e.noteExpressionValue.typeId, known);
            if (!known) {
                break;
            }
            events::NoteId id;
            id.id = e.noteExpressionValue.noteId;
            id.port = port;
            static_cast<void>(eventsIn_.push(events::Event::makeExpression(frame, id, kind, expressionValueIn(kind, e.noteExpressionValue.value))));
            break;
        }
        default:
            break; // data (sysex), chords, scales and text carry nothing the instance consumes yet
        }
    }
}

void Plugin::translateEventsOut(Vst::IEventList* events, std::uint32_t frames) noexcept {
    if (events == nullptr || noteOutputs_ == 0) {
        eventsOut_.clear();
        return;
    }
    for (const events::Event& event : eventsOut_) {
        const int32 offset = frames == 0 ? 0 : static_cast<int32>(std::min<std::uint32_t>(event.frame, frames - 1));
        Vst::Event e{};
        e.sampleOffset = offset;
        e.ppqPosition = 0.0;
        e.flags = 0;
        const events::NoteId* note = event.noteId();
        e.busIndex = note != nullptr && note->port >= 0 ? std::min<int32>(note->port, static_cast<int32>(noteOutputs_) - 1) : 0;
        switch (event.kind) {
        case events::EventKind::NoteOn:
            e.type = Vst::Event::kNoteOnEvent;
            e.noteOn.channel = static_cast<int16>(std::max<std::int16_t>(event.noteOn.note.channel, 0));
            e.noteOn.pitch = static_cast<int16>(std::clamp<std::int16_t>(event.noteOn.note.key, 0, 127));
            e.noteOn.tuning = event.noteOn.tuning * 100.0f;
            e.noteOn.velocity = event.noteOn.velocity;
            e.noteOn.length = static_cast<int32>(event.noteOn.length);
            e.noteOn.noteId = event.noteOn.note.id;
            break;
        case events::EventKind::NoteOff:
            e.type = Vst::Event::kNoteOffEvent;
            e.noteOff.channel = static_cast<int16>(std::max<std::int16_t>(event.noteOff.note.channel, 0));
            e.noteOff.pitch = static_cast<int16>(std::clamp<std::int16_t>(event.noteOff.note.key, 0, 127));
            e.noteOff.velocity = event.noteOff.velocity;
            e.noteOff.noteId = event.noteOff.note.id;
            e.noteOff.tuning = 0.0f;
            break;
        case events::EventKind::NoteExpression: {
            const Vst::NoteExpressionTypeID type = expressionIdOf(event.expression.kind);
            if (type == Vst::kInvalidTypeID) {
                continue;
            }
            e.type = Vst::Event::kNoteExpressionValueEvent;
            e.noteExpressionValue.typeId = type;
            e.noteExpressionValue.noteId = event.expression.note.id;
            e.noteExpressionValue.value = expressionValueOut(event.expression.kind, event.expression.value);
            break;
        }
        case events::EventKind::Midi1: {
            const std::uint8_t status = event.midi1.status();
            e.busIndex = std::min<int32>(event.midi1.port, static_cast<int32>(noteOutputs_) - 1);
            e.type = Vst::Event::kLegacyMIDICCOutEvent;
            e.midiCCOut.channel = static_cast<Steinberg::int8>(event.midi1.channel());
            if (status == 0xB0) {
                e.midiCCOut.controlNumber = event.midi1.bytes[1];
                e.midiCCOut.value = static_cast<Steinberg::int8>(event.midi1.bytes[2]);
                e.midiCCOut.value2 = 0;
            } else if (status == 0xE0) {
                e.midiCCOut.controlNumber = Vst::kPitchBend;
                e.midiCCOut.value = static_cast<Steinberg::int8>(event.midi1.bytes[1]);
                e.midiCCOut.value2 = static_cast<Steinberg::int8>(event.midi1.bytes[2]);
            } else if (status == 0xD0) {
                e.midiCCOut.controlNumber = Vst::kAfterTouch;
                e.midiCCOut.value = static_cast<Steinberg::int8>(event.midi1.bytes[1]);
                e.midiCCOut.value2 = 0;
            } else if (status == 0xC0) {
                e.midiCCOut.controlNumber = Vst::kCtrlProgramChange;
                e.midiCCOut.value = static_cast<Steinberg::int8>(event.midi1.bytes[1]);
                e.midiCCOut.value2 = 0;
            } else if (status == 0xA0) {
                e.midiCCOut.controlNumber = Vst::kCtrlPolyPressure;
                e.midiCCOut.value = static_cast<Steinberg::int8>(event.midi1.bytes[1]);
                e.midiCCOut.value2 = static_cast<Steinberg::int8>(event.midi1.bytes[2]);
            } else {
                continue; // notes travel as note events; other messages have no VST3 form
            }
            break;
        }
        default:
            continue; // NoteEnd and NoteChoke have no VST3 equivalent
        }
        static_cast<void>(events->addEvent(e));
    }
    eventsOut_.clear();
}

tresult PLUGIN_API Plugin::process(Vst::ProcessData& data) {
    if (!active_) {
        return kResultFalse;
    }
    if (data.numSamples < 0 || static_cast<std::uint32_t>(data.numSamples) > maxFrames_) {
        return kInvalidArgument;
    }
    const auto frames = static_cast<std::uint32_t>(data.numSamples);
    rt::RealtimeScope scope(context_);
    eventsIn_.clear();
    eventsOut_.clear();
    if (data.processContext != nullptr) {
        transport_ = transportOf(*data.processContext);
        hasTransport_ = true;
    }
    // Events first so that controller changes can address the notes starting in this block; the
    // stream keeps everything in frame order regardless.
    beginBlockNotes();
    translateEventsIn(data.inputEvents, frames);
    echoes_.collect(echoClock_, echoTimeout_); // before the host's points: their echoes may be among them
    translateParameterChanges(data.inputParameterChanges, frames);
    if (frames == 0) {
        // A parameter flush without audio: points apply at once, the model may answer with events.
        instance_->flush(eventsIn_, eventsOut_);
        translateEventsOut(data.outputEvents, 0);
        return kResultOk;
    }
    // A block must be the width the setup agreed on: the scratch was sized for one of the two, and
    // a host that changes its mind mid-stream has broken the contract rather than found a feature.
    if (data.symbolicSampleSize != (wide_ ? Vst::kSample64 : Vst::kSample32)) {
        return kInvalidArgument;
    }
    const bool wide = wide_;
    // Where the next bus's channels live in the scratch. Buses take their layout's full channel
    // count whether or not the host filled it, so the run for a bus never moves between blocks.
    std::size_t narrowedAt = 0;
    for (std::size_t i = 0; i < inputs_.size(); ++i) {
        processor::InputBus& bus = inputs_[i];
        float** narrowed = nullptr;
        if (wide) {
            narrowed = narrowedChannels_.data() + narrowedAt;
            narrowedAt += bus.layout.channelCount();
        }
        bool supplied = i < static_cast<std::size_t>(std::max(data.numInputs, 0)) && data.inputs[i].numChannels > 0 && data.inputs[i].channelBuffers32 != nullptr;
        const std::uint32_t channels = supplied ? std::min(static_cast<std::uint32_t>(data.inputs[i].numChannels), bus.layout.channelCount()) : 0;
        // A host may keep the channel-buffer array of an inactive bus and leave its sample pointers null
        // (ivstaudioprocessor.h): such a bus is absent, not audio to hand on or narrow.
        for (std::uint32_t c = 0; supplied && c < channels; ++c) {
            supplied = wide ? data.inputs[i].channelBuffers64[c] != nullptr : data.inputs[i].channelBuffers32[c] != nullptr;
        }
        if (supplied) {
            const Vst::AudioBusBuffers& buffers = data.inputs[i];
            if (wide) {
                for (std::uint32_t c = 0; c < channels; ++c) {
                    const double* source = buffers.channelBuffers64[c];
                    float* destination = narrowed[c];
                    for (std::uint32_t f = 0; f < frames; ++f) {
                        destination[f] = static_cast<float>(source[f]);
                    }
                }
                bus.audio = audio::View<const float>(narrowed, channels, frames);
            } else {
                bus.audio = audio::View<const float>(const_cast<const float* const*>(buffers.channelBuffers32), channels, frames);
            }
            bus.constantMask = static_cast<processor::ConstantMask>(buffers.silenceFlags);
        } else {
            // Nothing is invented here: the instance turns what the host left out into silence at
            // the configured width, and `active` stays the activation the setup agreed (ADR-0049).
            bus.audio = audio::View<const float>{};
            bus.constantMask = 0;
        }
    }
    for (std::size_t i = 0; i < outputs_.size(); ++i) {
        processor::OutputBus& bus = outputs_[i];
        float** narrowed = nullptr;
        if (wide) {
            narrowed = narrowedChannels_.data() + narrowedAt;
            narrowedAt += bus.layout.channelCount();
        }
        bool supplied = i < static_cast<std::size_t>(std::max(data.numOutputs, 0)) && data.outputs[i].numChannels > 0 && data.outputs[i].channelBuffers32 != nullptr;
        const std::uint32_t channels = supplied ? std::min(static_cast<std::uint32_t>(data.outputs[i].numChannels), bus.layout.channelCount()) : 0;
        // As for an input bus above: a host may keep the channel-buffer array of an inactive output bus and
        // leave its sample pointers null. Only the array was checked here until 2026-11-11, so the model
        // wrote through a null pointer in a 32-bit setup and the copy back to the host's doubles did in a
        // 64-bit one (found by reading). Such a bus is absent: nothing of it is written.
        for (std::uint32_t c = 0; supplied && c < channels; ++c) {
            supplied = wide ? data.outputs[i].channelBuffers64[c] != nullptr : data.outputs[i].channelBuffers32[c] != nullptr;
        }
        if (supplied) {
            const Vst::AudioBusBuffers& buffers = data.outputs[i];
            bus.audio = audio::View<float>(wide ? narrowed : buffers.channelBuffers32, channels, frames);
            bus.constantMask = 0;
            bus.active = true;
        } else {
            bus.audio = audio::View<float>{};
            bus.constantMask = 0;
            bus.active = false;
        }
    }
    std::uint32_t flags = 0;
    if (data.processContext != nullptr && (data.processContext->state & Vst::ProcessContext::kContTimeValid) != 0) {
        position_ = data.processContext->continousTimeSamples;
        flags |= processor::FlagSteadyTime;
    }
    if (renderMode_ == processor::RenderMode::Offline || data.processMode == Vst::kOffline) {
        flags |= processor::FlagOffline;
    }
    if (prefetch_ || data.processMode == Vst::kPrefetch) {
        flags |= processor::FlagPrefetch;
    }
    processor::Block block;
    block.inputs = inputs_;
    block.outputs = outputs_;
    block.eventsIn = &eventsIn_;
    block.eventsOut = &eventsOut_;
    block.transport = hasTransport_ ? &transport_ : nullptr;
    block.frames = frames;
    block.position = position_;
    block.flags = flags;
    block.rt = &scope.token();
    static_cast<void>(instance_->process(block));
    for (std::size_t i = 0; i < outputs_.size() && i < static_cast<std::size_t>(std::max(data.numOutputs, 0)); ++i) {
        // A channel is reported silent only when it is constant and that constant is zero.
        Steinberg::uint64 silence = 0;
        const processor::OutputBus& bus = outputs_[i];
        for (std::uint32_t c = 0; c < bus.audio.numChannels() && c < 64; ++c) {
            if (processor::isConstant(bus.constantMask, c) && bus.audio.at(c, 0) == 0.0f) {
                silence |= Steinberg::uint64{1} << c;
            }
        }
        if (wide && data.outputs[i].channelBuffers64 != nullptr) {
            // Back out to the host's doubles. Every frame is written, a constant channel included:
            // the host's buffer holds whatever was there last block, and it is not ours to leave.
            for (std::uint32_t c = 0; c < bus.audio.numChannels(); ++c) {
                const float* source = bus.audio.data(c);
                double* destination = data.outputs[i].channelBuffers64[c];
                for (std::uint32_t f = 0; f < frames; ++f) {
                    destination[f] = static_cast<double>(source[f]);
                }
            }
        }
        data.outputs[i].silenceFlags = silence;
    }
    position_ += frames;
    echoClock_ += frames;
    translateEventsOut(data.outputEvents, frames);
    reportDrops(scope.token().log());
    return kResultOk;
}

// ---- the view -----------------------------------------------------------------------------------------------

#if KEEL_HAS_UI

Gui::Gui(const base::NonRealtime& nrt, processor::Instance& instance, EditorFactory factory, Plugin& plugin) : owner(&plugin) {
    auto f = ui::text::FontLibrary::create(nrt);
    if (!f.ok()) {
        return;
    }
    fonts = std::move(f.value());
    editor = factory(nrt, instance, *fonts);
    if (editor == nullptr) {
        return;
    }
    // What the person's system asks, then the appearance they chose, before the size: another
    // appearance can want another size (docs/VISUAL_SYSTEM.md §11, §15).
    editor->scene().setSystemPreferences(ui::platform::systemPreferences());
    editor->rememberAppearance(nrt);
    auto r = ui::gpu::Renderer::create(nrt, {});
    if (!r.ok()) {
        editor.reset();
        return;
    }
    renderer = std::move(r.value());
    renderer->setGlyphRasterizer(&fonts->rasterizer());
    sizing = ui::EditorSizing(editor->sizePolicy(), editor->preferredSize());
    const processor::Instance::EditorState stored = instance.editorState();
    const ui::EditorGeometry recorded{{stored.width, stored.height}, stored.zoom};
    geometry = sizing.restore(recorded);
    fitting = sizing.resizable() && !ui::EditorSizing::recorded(recorded);
    editor->scene().setSize(geometry.layout);
}

// The view and the host's frame (docs/adr/0047-resizable-editors.md, "The host's allocation").
//
// Three sizes meet here: the frame the host made, the editor's window inside it, and the size the
// editor's policy would choose. Until 2026-11-11 the window took the policy's size and onSize said
// yes: a host that sent a rectangle the policy would change - a remembered frame, another version's
// proportions - kept its frame, got a smaller window inside it and was told all was well. That is
// the uncovered strip measured in Inside your Head, Matter Resonator and the Electronic Bass Synth
// Machine (Codex's reports of 2026-10-29). Now:
//
//   - the WINDOW is what the host allocated, always: the rectangle of onSize, or the client area of
//     the window the host put the view in, read at attached() and on every tick, since a host may
//     size its frame and never say so;
//   - the GEOMETRY is the allowed size nearest to that, and only an allowed size somebody chose is
//     recorded in the project;
//   - when the two differ the host is ASKED for the allowed size through IPlugFrame, once for each
//     allocation and never from inside its own answer. A host that follows ends at an allowed size;
//     one that refuses keeps an editor that still covers its frame, magnified or laid out to fit.
class PlugView final : public RefCounted, public Steinberg::IPlugView, public Steinberg::IPlugViewContentScaleSupport {
public:
    explicit PlugView(Plugin& owner) : owner_(&owner) {
        owner_->retain();
        gui_ = std::make_unique<Gui>(owner_->nrt_, owner_->instance(), owner_->definition().createEditor, *owner_);
        if (!gui_->ok()) {
            gui_.reset();
        } else {
            gui_->view = this;
        }
    }
    ~PlugView() override {
        if (owner_->view_ == this) {
            owner_->view_ = nullptr;
        }
        retired_.clear(); // windows first: each renders the scene the gui owns
        gui_.reset();
        if (frame_ != nullptr) {
            frame_->release();
        }
        owner_->release();
    }
    [[nodiscard]] bool ok() const noexcept { return gui_ != nullptr; }

    tresult PLUGIN_API queryInterface(const TUID requested, void** obj) override {
        if (obj == nullptr) {
            return kInvalidArgument;
        }
        *obj = nullptr;
        if (iidIs<Steinberg::FUnknown>(requested) || iidIs<Steinberg::IPlugView>(requested)) {
            *obj = static_cast<Steinberg::IPlugView*>(this);
        } else if (iidIs<Steinberg::IPlugViewContentScaleSupport>(requested)) {
            *obj = static_cast<Steinberg::IPlugViewContentScaleSupport*>(this);
        } else {
            return kNoInterface;
        }
        retain();
        return kResultOk;
    }
    uint32 PLUGIN_API addRef() override { return retain(); }
    uint32 PLUGIN_API release() override { return drop(); }

    tresult PLUGIN_API isPlatformTypeSupported(Steinberg::FIDString type) override {
        return type != nullptr && std::strcmp(type, Steinberg::kPlatformTypeHWND) == 0 ? kResultTrue : kResultFalse;
    }

    tresult PLUGIN_API attached(void* parent, Steinberg::FIDString type) override {
        if (gui_ == nullptr || parent == nullptr || isPlatformTypeSupported(type) != kResultTrue || gui_->window != nullptr || negotiating_) {
            return kResultFalse;
        }
        const Hold held(*this);
        const ui::PixelSize announced = gui_->sizing.pixels(gui_->geometry, scaleNow());
        ui::platform::WindowOptions options;
        options.parent = parent;
        options.size = ui::EditorSizing::client(gui_->geometry);
        if (gui_->sizing.resizing() == ui::Resizing::Zoom) {
            options.contentSize = gui_->sizing.preferred();
        }
        options.visible = true;
        options.tickIntervalMs = 33;
        options.hostKeyboard = true;
        auto created = ui::platform::Window::create(owner_->nrt_, options, gui_->editor->scene(), *gui_->renderer);
        if (!created.ok()) {
            return kResultFalse;
        }
        gui_->window = std::move(created.value());
        gui_->window->setListener(gui_.get());
        const std::uint64_t attachment = ++attachment_;
        asked_ = {};
        asks_ = kAsksInARow;
        seenFrame_ = {};
        // The window measured its parent's monitor exactly, and an editor with nothing recorded now
        // takes that monitor's room. The host sized its frame from getSize, perhaps at another scale
        // or for another monitor, and hears of the difference here, where IPlugView allows it.
        fitRoom(parent);
        const ui::PixelSize pixels = gui_->sizing.pixels(gui_->geometry, scaleNow());
        applyPixels(pixels, false);
        if (!(pixels == announced)) {
            static_cast<void>(resizeHost(pixels, false));
        }
        // And then the frame the host actually made is the size the window has, whatever getSize
        // said: a host may have built it from a remembered size, or from another version's.
        if (attachment == attachment_ && gui_->window != nullptr) {
            followFrame(true);
        }
        return kResultOk;
    }

    tresult PLUGIN_API removed() override {
        ++attachment_;
        asked_ = {};
        seenFrame_ = {};
        if (gui_ != nullptr) {
            keys_.blur(gui_->editor->scene());
            if (inWindowCallback_ > 0 && gui_->window != nullptr) {
                // The host took the view away from inside a call the window itself is making (a
                // resize request from a tick or from a change of scale): the window outlives that
                // call and is destroyed when it returns.
                gui_->window->setListener(nullptr);
                gui_->window->hide();
                retired_.push_back(std::move(gui_->window));
            } else {
                gui_->window.reset();
            }
        }
        return kResultOk;
    }

    tresult PLUGIN_API onWheel(float) override { return kResultFalse; }
    tresult PLUGIN_API onKeyDown(Steinberg::char16 key, int16 code, int16 modifiers) override {
        return gui_ && gui_->window && keys_.dispatch(gui_->editor->scene(),key,code,modifiers,true) ? kResultTrue : kResultFalse;
    }
    tresult PLUGIN_API onKeyUp(Steinberg::char16 key, int16 code, int16 modifiers) override {
        return gui_ && gui_->window && keys_.dispatch(gui_->editor->scene(),key,code,modifiers,false) ? kResultTrue : kResultFalse;
    }

    tresult PLUGIN_API getSize(Steinberg::ViewRect* size) override {
        if (size == nullptr || gui_ == nullptr) {
            return kInvalidArgument;
        }
        if (gui_->window == nullptr) {
            fitRoom(nullptr); // at the scale the host has given by now
        }
        // Attached, the size is the window's own: what the host allocated, which is what it must
        // hear back. Before that, the size the editor would open at.
        const ui::PixelSize pixels = shownPixels();
        *size = Steinberg::ViewRect(0, 0, static_cast<int32>(pixels.width), static_cast<int32>(pixels.height));
        return kResultOk;
    }

    tresult PLUGIN_API onSize(Steinberg::ViewRect* newSize) override {
        if (newSize == nullptr || gui_ == nullptr) {
            return kInvalidArgument;
        }
        // In 64 bits: a rectangle's own width overflows an int32 at its extremes. A rectangle no
        // window can have is refused before anything changes.
        const std::int64_t width = static_cast<std::int64_t>(newSize->right) - static_cast<std::int64_t>(newSize->left);
        const std::int64_t height = static_cast<std::int64_t>(newSize->bottom) - static_cast<std::int64_t>(newSize->top);
        if (width <= 0 || height <= 0 || width > ui::EditorSizing::kMaximumPixels || height > ui::EditorSizing::kMaximumPixels) {
            return kInvalidArgument;
        }
        const Hold held(*this);
        const ui::PixelSize given{static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height)};
        if (gui_->window == nullptr && !(gui_->sizing.fit(given, scaleNow()) == given)) {
            // Not attached: no window to give the size to, and not a size the editor would open at.
            return kResultFalse;
        }
        sizedByHost_ = true;
        // The host resizes its frame first and tells the view last (IPlugView's order), so the window
        // takes exactly what it is told, whatever the policy would have chosen: it then covers the
        // frame. Only a change is a choice: a host confirming the size the editor has records
        // nothing, or an editor that opened within its monitor's room would be pinned to that
        // monitor in the project. And only an allowed size is recorded (take()).
        take(given, !quiet_ && !(given == shownPixels()));
        return kResultOk;
    }

    tresult PLUGIN_API onFocus(Steinberg::TBool focused) override {
        if(!focused && gui_) keys_.blur(gui_->editor->scene());
        return kResultOk;
    }

    tresult PLUGIN_API setFrame(Steinberg::IPlugFrame* frame) override {
        // The new one is held before the old one is let go: a host may set the frame it already set,
        // and releasing first would let go of the only reference to it.
        if (frame != nullptr) {
            frame->addRef();
        }
        Steinberg::IPlugFrame* const previous = frame_;
        frame_ = frame;
        if (previous != nullptr) {
            previous->release();
        }
        if (previous != frame) {
            asked_ = {}; // another frame has not been asked yet
            asks_ = kAsksInARow;
        }
        return kResultOk;
    }

    tresult PLUGIN_API canResize() override { return gui_ != nullptr && gui_->sizing.resizable() ? kResultTrue : kResultFalse; }

    tresult PLUGIN_API checkSizeConstraint(Steinberg::ViewRect* rect) override {
        if (rect == nullptr) {
            return kInvalidArgument;
        }
        if (gui_ == nullptr) {
            return kResultFalse;
        }
        const ui::PixelSize fitted = gui_->sizing.fit(pixelsOf(*rect), scaleNow());
        // In 64 bits, and held to an int32: a rectangle whose corner is near the type's limit.
        const auto edge = [](int32 from, std::uint32_t length) noexcept {
            return static_cast<int32>(std::min<std::int64_t>(static_cast<std::int64_t>(from) + static_cast<std::int64_t>(length),
                                                             std::numeric_limits<int32>::max()));
        };
        rect->right = edge(rect->left, fitted.width);
        rect->bottom = edge(rect->top, fitted.height);
        return kResultOk;
    }

    tresult PLUGIN_API setContentScaleFactor(ScaleFactor factor) override {
        // Answers getSize until the view is attached; the window then reads its monitor itself, and a
        // later change of monitor reaches the view through the window (scaleChanged).
        if (factor > 0.0f && factor <= 16.0f) {
            hostScale_ = factor;
        }
        return kResultTrue;
    }

    void clearHistory() noexcept {
        if (gui_ != nullptr && gui_->editor != nullptr) {
            gui_->editor->history().clear();
        }
    }

    /// The product asked for another size, in device-independent pixels (HostLink::requestResize).
    void requestResize(std::uint32_t width, std::uint32_t height) noexcept {
        if (gui_ == nullptr || !gui_->sizing.resizable()) {
            return;
        }
        const float scale = scaleNow();
        const auto toPixels = [scale](std::uint32_t dips) {
            return static_cast<std::uint32_t>(std::max(1L, std::lround(static_cast<double>(dips) * scale)));
        };
        const Hold held(*this);
        static_cast<void>(resizeHost(gui_->sizing.fit({toPixels(width), toPixels(height)}, scale), true));
    }

    /// The window's monitor changed its scale: the host is asked for the size that keeps the layout,
    /// or, while the editor is still fitting its room, for the size that fits the monitor it is on now.
    /// A host that keeps its frame keeps an editor that covers it, and the geometry becomes what that
    /// frame holds at the new scale.
    void scaleChanged() noexcept {
        if (gui_ == nullptr) {
            return;
        }
        const Hold held(*this);
        const WindowCallback inside(*this);
        if (gui_->window != nullptr) {
            fitRoom(gui_->window->nativeHandle());
        }
        if (!resizeHost(gui_->sizing.pixels(gui_->geometry, scaleNow()), false) && gui_->window != nullptr) {
            const float scale = scaleNow();
            gui_->geometry = gui_->sizing.geometry(gui_->sizing.fit(shownPixels(), scale), scale);
        }
    }

    /// The window's tick. First the frame: a host may have sized it without a word, and what it is
    /// asked in return it is asked outside the control mutex, since it may answer by calling back in.
    /// Then the editor's poll and the edits it made, under the mutex as every Control entry runs, and
    /// what they owe the host (edits, a rescan, a size) told once the mutex is free. The mutex is tried,
    /// never waited for, as in Plugin::serviceMainThread: a tick it is busy for is skipped.
    void tick() {
        if (gui_ == nullptr || gui_->window == nullptr) {
            return;
        }
        const Hold held(*this);
        const WindowCallback inside(*this);
        followFrame(false);
        if (gui_ == nullptr || gui_->window == nullptr) {
            return; // the host took the view away while it was asked
        }
        {
            const TryLock lock(owner_->instance().controlMutex());
            if (lock) {
                if (gui_->editor != nullptr) {
                    gui_->editor->poll();
                }
                owner_->drainEditsToHost();
            }
        }
        owner_->deliverToHost();
    }

private:
    /// Keeps the view alive across a call that reaches the host, which may let go of it inside.
    /// Declared first in a function, so that it is the last thing the function does.
    struct Hold {
        explicit Hold(PlugView& view) noexcept : view_(view) { view_.retain(); }
        ~Hold() { view_.drop(); }
        Hold(const Hold&) = delete;
        Hold& operator=(const Hold&) = delete;
        PlugView& view_;
    };

    /// Marks a call the window itself is making into the view. A window removed inside one is kept
    /// until the outermost returns (removed()), since its own code is still on the stack.
    struct WindowCallback {
        explicit WindowCallback(PlugView& view) noexcept : view_(view) { ++view_.inWindowCallback_; }
        ~WindowCallback() {
            if (--view_.inWindowCallback_ == 0) {
                view_.retired_.clear();
            }
        }
        WindowCallback(const WindowCallback&) = delete;
        WindowCallback& operator=(const WindowCallback&) = delete;
        PlugView& view_;
    };

    /// The device pixels the editor's geometry stands for, at the scale it is shown at.
    [[nodiscard]] ui::PixelSize currentPixels() const noexcept { return gui_->sizing.pixels(gui_->geometry, scaleNow()); }

    /// The device pixels the editor is shown at: its window's while it has one, which are the
    /// host's allocation and may be a size the policy would not choose; else its geometry's.
    [[nodiscard]] ui::PixelSize shownPixels() const noexcept {
        if (gui_->window != nullptr) {
            return {gui_->window->pixelWidth(), gui_->window->pixelHeight()};
        }
        return currentPixels();
    }

    /// The host has given the view `allocated` device pixels: through onSize, or by sizing the window
    /// the view sits in. The window takes exactly that. The geometry becomes the allowed size nearest
    /// to it, and `remember` records that geometry: what a person chose by dragging the host's
    /// frame, held to the policy. For an allocation the policy would change the host is also asked
    /// for the allowed size, once for each such allocation and never from inside a request of the
    /// view's own, so a host that answers a request with another unsupported size cannot start a
    /// loop.
    void take(ui::PixelSize allocated, bool remember) {
        const float scale = scaleNow();
        const ui::PixelSize fitted = gui_->sizing.fit(allocated, scale);
        const bool allowed = fitted == allocated;
        if (gui_->window != nullptr && (gui_->window->pixelWidth() != allocated.width || gui_->window->pixelHeight() != allocated.height)) {
            gui_->window->setPixelSize(allocated.width, allocated.height);
        }
        gui_->geometry = gui_->sizing.geometry(fitted, scale);
        if (remember && gui_->sizing.resizable()) {
            record(); // the allowed size nearest what was chosen, never the rectangle itself
        }
        if (allowed) {
            asked_ = {};
            asks_ = kAsksInARow;
            return;
        }
        if (negotiating_ || frame_ == nullptr || gui_->window == nullptr) {
            return;
        }
        if ((allocated == asked_.pixels && scale == asked_.scale) || asks_ == 0) {
            return; // this allocation was answered already, or the host keeps sending others
        }
        --asks_;
        asked_ = {allocated, scale};
        static_cast<void>(resizeHost(fitted, false));
    }

    /// Holds the window to the frame the host made for it: the client area of the window it sits in.
    /// A host need not say when it sizes that frame - Ableton Live opens it at a remembered size
    /// without an onSize (Inside your Head, 2026-10-29) - so the frame itself is read, at attached()
    /// (`opening`) and on every tick. A frame that changed between two ticks at one scale is somebody
    /// dragging it, which is a choice; a frame found at another size on opening, or after the scale
    /// changed, is not.
    void followFrame(bool opening) {
        if (gui_ == nullptr || gui_->window == nullptr || negotiating_) {
            return;
        }
        const ui::platform::ClientArea area = ui::platform::parentClientArea(gui_->window->nativeHandle());
        if (area.width == 0 || area.height == 0 || area.width > ui::EditorSizing::kMaximumPixels ||
            area.height > ui::EditorSizing::kMaximumPixels) {
            return; // no frame to read, or one no window can match
        }
        const ui::PixelSize frame{area.width, area.height};
        const float scale = scaleNow();
        const bool dragged = !opening && seenFrame_.pixels.width != 0 && !(frame == seenFrame_.pixels) && scale == seenFrame_.scale;
        seenFrame_ = {frame, scale};
        if (frame == shownPixels()) {
            return;
        }
        take(frame, dragged);
    }

    /// Records the geometry in the instance's state, which only a size a person or the product
    /// chose should do: a size merely carried to another scale is not a choice, and saving it would
    /// pin a project to a product's old preferred size.
    void record() {
        owner_->instance().setEditorState({gui_->geometry.layout.width, gui_->geometry.layout.height, gui_->geometry.zoom});
        gui_->fitting = false;
    }

    /// An editor with nothing recorded takes the room of the monitor nearest `window`, the host's
    /// frame or the editor's own window; with none yet, the monitor the host most likely opens it on.
    /// The room is the monitor's work area less what a host's frame takes (ui::EditorSizing::room).
    void fitRoom(void* window) noexcept {
        if (gui_ == nullptr || !gui_->fitting) {
            return;
        }
        const float scale = scaleNow();
        const ui::platform::WorkArea area = ui::platform::workArea(window);
        gui_->geometry = gui_->sizing.opening({}, ui::EditorSizing::room({area.width, area.height}, scale), scale);
    }

    /// A rectangle's size in device pixels, worked out in 64 bits and held to what a window can be:
    /// a rectangle's own getWidth() overflows an int32 at its extremes.
    [[nodiscard]] static ui::PixelSize pixelsOf(const Steinberg::ViewRect& rect) noexcept {
        const auto axis = [](int32 from, int32 to) noexcept {
            const std::int64_t length = static_cast<std::int64_t>(to) - static_cast<std::int64_t>(from);
            return static_cast<std::uint32_t>(std::clamp<std::int64_t>(length, 1, ui::EditorSizing::kMaximumPixels));
        };
        return {axis(rect.left, rect.right), axis(rect.top, rect.bottom)};
    }

    /// Device pixels per device-independent pixel: the window's monitor once attached, before that
    /// the host's content scale or the system's.
    [[nodiscard]] float scaleNow() const noexcept {
        if (gui_ != nullptr && gui_->window != nullptr) {
            return gui_->window->dpiScale();
        }
        return hostScale_ > 0.0f ? hostScale_ : ui::platform::systemScale();
    }

    /// Gives the editor `fitted` device pixels of its own accord: a size its policy allows, for its
    /// geometry and its window both. What the host allocates goes through take() instead.
    void applyPixels(ui::PixelSize fitted, bool remember) {
        gui_->geometry = gui_->sizing.geometry(fitted, scaleNow());
        if (gui_->window != nullptr && (gui_->window->pixelWidth() != fitted.width || gui_->window->pixelHeight() != fitted.height)) {
            gui_->window->setPixelSize(fitted.width, fitted.height);
        }
        if (remember && gui_->sizing.resizable()) {
            record();
        }
    }

    /// Asks the host's frame for `fitted` device pixels; true when the host agreed and the view is
    /// still attached as it was. IPlugFrame has the host resize its frame and call onSize within the
    /// call, and what the host says there is what the window takes. A host that agrees without
    /// calling onSize gets the window at what its frame now measures, or at the size it agreed to
    /// where no frame can be read. A size the product asked for (`remember`) is recorded even when
    /// the editor already had it. Never re-entered: a request made while one is in flight is dropped.
    bool resizeHost(ui::PixelSize fitted, bool remember) {
        if (frame_ == nullptr || gui_ == nullptr || negotiating_) {
            return false;
        }
        Steinberg::IPlugFrame* const frame = frame_;
        frame->addRef(); // the host may set another frame inside the call
        const std::uint64_t attachment = attachment_;
        Steinberg::ViewRect rect(0, 0, static_cast<int32>(fitted.width), static_cast<int32>(fitted.height));
        const bool wasQuiet = quiet_;
        quiet_ = !remember;
        negotiating_ = true;
        sizedByHost_ = false;
        const bool accepted = frame->resizeView(this, &rect) == kResultTrue;
        const bool sized = sizedByHost_;
        negotiating_ = false;
        quiet_ = wasQuiet;
        frame->release();
        if (gui_ == nullptr || attachment != attachment_ || !accepted) {
            return false; // refused, or the host took the view away inside the call
        }
        if (!sized) {
            ui::PixelSize given = fitted;
            if (gui_->window != nullptr) {
                const ui::platform::ClientArea area = ui::platform::parentClientArea(gui_->window->nativeHandle());
                if (area.width != 0 && area.height != 0 && area.width <= ui::EditorSizing::kMaximumPixels &&
                    area.height <= ui::EditorSizing::kMaximumPixels) {
                    given = {area.width, area.height};
                }
            }
            take(given, false);
        }
        if (remember && gui_->sizing.resizable() && gui_->sizing.fit(shownPixels(), scaleNow()) == shownPixels()) {
            record();
        }
        return true;
    }

    /// How many allocations in a row the host is asked to correct before the view stops asking. An
    /// allowed allocation, or another frame, restores the count: what bounds a host that answers
    /// every request with yet another size the policy would change.
    static constexpr int kAsksInARow = 4;

    /// An allocation and the scale it was seen at.
    struct Allocation {
        ui::PixelSize pixels;
        float scale = 0.0f;
    };

    Plugin* owner_;
    std::unique_ptr<Gui> gui_;
    ViewKeys keys_;
    Steinberg::IPlugFrame* frame_ = nullptr;
    float hostScale_ = 0.0f;    ///< the host's content scale, used until the view is attached
    bool quiet_ = false;        ///< inside a resize the view asked for without it being anyone's choice
    bool negotiating_ = false;  ///< inside IPlugFrame::resizeView: nothing asks the host again from here
    bool sizedByHost_ = false;  ///< the host called onSize since the last request began
    int asks_ = kAsksInARow;    ///< requests left for allocations the policy would change
    Allocation asked_;          ///< the last such allocation the host was asked to correct
    Allocation seenFrame_;      ///< the host's frame as the last look found it
    std::uint64_t attachment_ = 0; ///< counts attached() and removed(): how a call learns the host did either inside it
    int inWindowCallback_ = 0;  ///< depth of calls the window itself is making into the view
    std::vector<std::unique_ptr<ui::platform::Window>> retired_; ///< removed inside such a call, destroyed after it
};

void Gui::onTick(ui::platform::Window&) {
    if (view != nullptr) {
        view->tick();
    }
}

void Gui::onScaleChanged(ui::platform::Window&, float) {
    if (view != nullptr) {
        view->scaleChanged();
    }
}

Steinberg::IPlugView* PLUGIN_API Plugin::createView(Steinberg::FIDString name) {
    if (name == nullptr || std::strcmp(name, Vst::ViewType::kEditor) != 0 || definition_->createEditor == nullptr) {
        return nullptr;
    }
    auto* view = new (std::nothrow) PlugView(*this);
    if (view == nullptr) {
        return nullptr;
    }
    if (!view->ok()) {
        view->release();
        return nullptr;
    }
    view_ = view;
    return view;
}

void Plugin::resizeRequested(std::uint32_t width, std::uint32_t height) noexcept {
    if (view_ != nullptr) {
        view_->requestResize(width, height);
    }
}

void Plugin::clearEditorHistory() noexcept {
    if (view_ != nullptr) {
        view_->clearHistory();
    }
}

#else

Steinberg::IPlugView* PLUGIN_API Plugin::createView(Steinberg::FIDString) { return nullptr; }
void Plugin::resizeRequested(std::uint32_t, std::uint32_t) noexcept {}
void Plugin::clearEditorHistory() noexcept {}

#endif

// ---- the factory ------------------------------------------------------------------------------------------

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wnon-virtual-dtor" // as for Plugin
#endif
class Factory final : public RefCounted, public Steinberg::IPluginFactory3 {
public:
    explicit Factory(const Definition& definition) : definition_(&definition) {}

    tresult PLUGIN_API queryInterface(const TUID requested, void** obj) override {
        if (obj == nullptr) {
            return kInvalidArgument;
        }
        *obj = nullptr;
        if (iidIs<Steinberg::FUnknown>(requested) || iidIs<Steinberg::IPluginFactory>(requested) || iidIs<Steinberg::IPluginFactory2>(requested) ||
            iidIs<Steinberg::IPluginFactory3>(requested)) {
            *obj = static_cast<Steinberg::IPluginFactory3*>(this);
            retain();
            return kResultOk;
        }
        return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return retain(); }
    uint32 PLUGIN_API release() override { return drop(); }

    tresult PLUGIN_API getFactoryInfo(Steinberg::PFactoryInfo* info) override {
        if (info == nullptr) {
            return kInvalidArgument;
        }
        const processor::Spec& spec = *definition_->spec;
        *info = Steinberg::PFactoryInfo(spec.vendor, spec.url, "", Vst::kDefaultFactoryFlags);
        return kResultOk;
    }

    int32 PLUGIN_API countClasses() override { return 1; }

    tresult PLUGIN_API getClassInfo(int32 index, Steinberg::PClassInfo* info) override {
        if (index != 0 || info == nullptr) {
            return kInvalidArgument;
        }
        *info = Steinberg::PClassInfo(definition_->classId, Steinberg::PClassInfo::kManyInstances, kVstAudioEffectClass, definition_->spec->name);
        return kResultOk;
    }

    tresult PLUGIN_API getClassInfo2(int32 index, Steinberg::PClassInfo2* info) override {
        if (index != 0 || info == nullptr) {
            return kInvalidArgument;
        }
        *info = classInfo2();
        return kResultOk;
    }

    tresult PLUGIN_API getClassInfoUnicode(int32 index, Steinberg::PClassInfoW* info) override {
        if (index != 0 || info == nullptr) {
            return kInvalidArgument;
        }
        const Steinberg::PClassInfo2 ascii = classInfo2();
        *info = Steinberg::PClassInfoW();
        info->fromAscii(ascii);
        toString128(definition_->spec->name, info->name, Steinberg::PClassInfo::kNameSize);
        toString128(definition_->spec->vendor, info->vendor, Steinberg::PClassInfoW::kVendorSize);
        return kResultOk;
    }

    tresult PLUGIN_API createInstance(Steinberg::FIDString cid, Steinberg::FIDString requested, void** obj) override {
        if (obj == nullptr) {
            return kInvalidArgument;
        }
        *obj = nullptr;
        if (cid == nullptr || requested == nullptr || !Steinberg::FUnknownPrivate::iidEqual(cid, definition_->classId)) {
            return kNoInterface;
        }
        if (definition_->spec == nullptr || !processor::isValid(*definition_->spec)) {
            return kNoInterface; // as the CLAP factory does: a malformed Spec is not published
        }
        auto* plugin = new (std::nothrow) Plugin(*definition_);
        if (plugin == nullptr) {
            return Steinberg::kOutOfMemory;
        }
        const tresult result = plugin->queryInterface(requested, obj);
        plugin->release();
        return result;
    }

    tresult PLUGIN_API setHostContext(Steinberg::FUnknown*) override { return kResultOk; }

private:
    [[nodiscard]] Steinberg::PClassInfo2 classInfo2() const {
        const processor::Spec& spec = *definition_->spec;
        return Steinberg::PClassInfo2(definition_->classId, Steinberg::PClassInfo::kManyInstances, kVstAudioEffectClass, spec.name, 0,
                                      definition_->subCategories.c_str(), spec.vendor, definition_->versionText.c_str(), kVstVersionString);
    }

    const Definition* definition_;
};
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

[[nodiscard]] std::uint32_t fnv1a32(const char* text, std::uint32_t seed) noexcept {
    std::uint32_t hash = seed;
    for (const char* p = text; p != nullptr && *p != '\0'; ++p) {
        hash ^= static_cast<unsigned char>(*p);
        hash *= 16777619u;
    }
    return hash;
}

} // namespace

void classIdFor(const char* specId, TUID out) noexcept {
    // Four 32-bit words from the id text, packed the way the SDK packs INLINE_UID so that the
    // string form hosts store is the same on every platform.
    const std::uint32_t l1 = fnv1a32(specId, 0x811C9DC5u);
    const std::uint32_t l2 = fnv1a32(specId, 0x9E3779B9u);
    const std::uint32_t l3 = fnv1a32(specId, 0x7F4A7C15u);
    const std::uint32_t l4 = fnv1a32(specId, 0x2545F491u);
    const Steinberg::FUID uid(l1, l2, l3, l4);
    uid.toTUID(out);
}

void describe(Definition& definition) {
    const processor::Spec& spec = *definition.spec;
    definition.versionText = std::to_string(spec.version.major) + "." + std::to_string(spec.version.minor) + "." + std::to_string(spec.version.patch);
    classIdFor(spec.id, definition.classId);
    std::string sub;
    const auto has = [&](processor::Category c) { return (spec.categories & static_cast<std::uint32_t>(c)) != 0; };
    if (has(processor::CategoryInstrument)) {
        sub = "Instrument";
        if (has(processor::CategorySampler)) {
            sub += "|Sampler";
        } else if (has(processor::CategoryDrum)) {
            sub += "|Drum";
        } else if (has(processor::CategorySynthesizer) || has(processor::CategoryGranular) || has(processor::CategorySpectral)) {
            sub += "|Synth";
        }
    } else {
        sub = "Fx";
        if (has(processor::CategoryFilter)) {
            sub += "|Filter";
        } else if (has(processor::CategoryEqualizer)) {
            sub += "|EQ";
        } else if (has(processor::CategoryDistortion)) {
            sub += "|Distortion";
        } else if (has(processor::CategoryDelay)) {
            sub += "|Delay";
        } else if (has(processor::CategoryReverb)) {
            sub += "|Reverb";
        } else if (has(processor::CategoryDynamics)) {
            sub += "|Dynamics";
        } else if (has(processor::CategoryModulation)) {
            sub += "|Modulation";
        } else if (has(processor::CategoryMastering)) {
            sub += "|Mastering";
        } else if (has(processor::CategorySpatial)) {
            sub += "|Spatial";
        } else if (has(processor::CategoryAnalyzer)) {
            sub += "|Analyzer";
        } else if (has(processor::CategoryUtility) || has(processor::CategoryMixing)) {
            sub += "|Tools";
        }
    }
    definition.subCategories = sub;
}

Steinberg::IPluginFactory* createFactory(const Definition& definition) {
    if (definition.spec == nullptr || definition.create == nullptr) {
        return nullptr;
    }
    return new (std::nothrow) Factory(definition);
}

Steinberg::FUnknown* createPluginObject(const Definition& definition) {
    if (definition.spec == nullptr || definition.create == nullptr) {
        return nullptr;
    }
    auto* plugin = new (std::nothrow) Plugin(definition);
    return plugin != nullptr ? plugin->identity() : nullptr;
}

namespace {
[[nodiscard]] Plugin* pluginOf(Steinberg::FUnknown* object) noexcept {
    if (object == nullptr) {
        return nullptr;
    }
    // Objects created here answer IComponent with their identity pointer, which is the Plugin's
    // IComponent base; a foreign object would give a different pointer or no interface.
    void* component = nullptr;
    if (object->queryInterface(Vst::IComponent::iid, &component) != kResultOk || component == nullptr) {
        return nullptr;
    }
    auto* candidate = static_cast<Vst::IComponent*>(component);
    candidate->release();
    void* processorPtr = nullptr;
    if (candidate->queryInterface(Vst::IProcessContextRequirements::iid, &processorPtr) != kResultOk || processorPtr == nullptr) {
        return nullptr;
    }
    static_cast<Vst::IProcessContextRequirements*>(processorPtr)->release();
    return static_cast<Plugin*>(candidate);
}
} // namespace

processor::Instance* instanceOf(Steinberg::FUnknown* object) noexcept {
    Plugin* plugin = pluginOf(object);
    return plugin != nullptr ? &plugin->instance() : nullptr;
}

void pumpMainThread(Steinberg::FUnknown* object) noexcept {
    Plugin* plugin = pluginOf(object);
    if (plugin != nullptr) {
        plugin->serviceMainThread();
    }
}

} // namespace keel::formats::vst3
