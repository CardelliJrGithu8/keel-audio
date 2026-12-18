#pragma once

#include <keel/base/roles.hpp>
#include <keel/presets/library.hpp>
#include <keel/processor/instance.hpp>
#include <keel/processor/model.hpp>
#include <keel/processor/spec.hpp>

#include <pluginterfaces/base/funknown.h>
#include <pluginterfaces/base/ipluginbase.h>

#include <memory>
#include <string>
#include <type_traits>

// The VST3 adapter (docs/PLUGIN_FORMATS.md §5, ADR-0010): implements the VST3 interfaces directly
// against the vendored `pluginterfaces` headers (MIT since SDK 3.8), without the SDK's helper
// classes. One object per plug-in instance serves as component, audio processor and edit
// controller; the factory advertises one class per bundle. This header is included by the
// adapter's own translation units, a bundle's generated entry file (formats/vst3/entry.cpp.in)
// and the tests; product code never sees it.
//
// Threads: the host's main thread for the factory, initialize/terminate, bus and parameter
// queries, state, edits and the view; the host's audio thread for setProcessing and process.

namespace keel::ui {
class Editor;
namespace text {
class FontLibrary;
}
} // namespace keel::ui

namespace keel::formats::vst3 {

using InstanceFactory = std::unique_ptr<processor::Instance> (*)(const base::NonRealtime& nrt, processor::HostLink& host);
using EditorFactory = std::unique_ptr<ui::Editor> (*)(const base::NonRealtime& nrt, processor::Instance& instance,
                                                      ui::text::FontLibrary& fonts);

/// One product model as the factory sees it: its Spec, how to create instances and editors, and
/// the class information derived from the Spec.
struct Definition {
    const processor::Spec* spec = nullptr;
    InstanceFactory create = nullptr;
    EditorFactory createEditor = nullptr; ///< set by KEEL_VST3_PLUGIN_WITH_EDITOR; enables the view
    presets::FactoryPresetsFn factoryPresets = nullptr; ///< the model's factory presets, or null: the program list (docs/PRESETS.md)
    /// The programs as they were for each engine version, or null (presets::EnginePresetProvidingModel): a
    /// program change recalls the program of the engine the instance's state plays on.
    presets::EngineFactoryPresetsFn factoryPresetsOnEngine = nullptr;
    std::string versionText;
    std::string subCategories; ///< "Instrument|Synth", "Fx|Filter", ...
    Steinberg::TUID classId{}; ///< derived from spec->id (classIdFor)
};

/// The class id a Spec id text maps to: stable for the life of a product, identical on every
/// platform in its string form. Changing the Spec id changes the class id, so hosts see a new
/// plug-in; keep the id text once a product has shipped.
void classIdFor(const char* specId, Steinberg::TUID out) noexcept;

/// Fills `definition` (version text, sub-categories, class id) from `definition.spec`.
void describe(Definition& definition);

/// A new factory object for `definition` (reference count 1; the host releases it).
[[nodiscard]] Steinberg::IPluginFactory* createFactory(const Definition& definition);

/// A new plug-in object for `definition` (reference count 1), as the factory creates it: query it
/// for IComponent, IAudioProcessor or IEditController. Tests and tools.
[[nodiscard]] Steinberg::FUnknown* createPluginObject(const Definition& definition);

/// The instance behind a plug-in object created here; null for a foreign object.
[[nodiscard]] processor::Instance* instanceOf(Steinberg::FUnknown* object) noexcept;

/// Runs the object's main-thread work at once: a program change the host automated, pending edits to
/// the host's component handler, then a latency the model reported. On Windows the thread that
/// initialised the object runs the same work from its message loop about thirty times a second,
/// editor or none (formats/vst3/src/main_thread.hpp); a test, or a host whose thread pumps no
/// messages, calls this itself. Main thread.
void pumpMainThread(Steinberg::FUnknown* object) noexcept;

/// Instance creation for a model type (models taking the NonRealtime token receive it).
template <processor::Model M>
std::unique_ptr<processor::Instance> makeInstance(const base::NonRealtime& nrt, processor::HostLink& host) {
    if constexpr (std::is_constructible_v<M, const base::NonRealtime&>) {
        return processor::Instance::create<M>(nrt, host, nrt);
    } else {
        return processor::Instance::create<M>(nrt, host);
    }
}

template <processor::Model M>
[[nodiscard]] Definition& definitionFor() {
    static Definition definition;
    static const bool ready = [] {
        definition.spec = &M::spec();
        definition.create = &makeInstance<M>;
        definition.factoryPresets = presets::factoryPresetsOf<M>();
        definition.factoryPresetsOnEngine = presets::engineFactoryPresetsOf<M>();
        describe(definition);
        return true;
    }();
    static_cast<void>(ready);
    return definition;
}

} // namespace keel::formats::vst3

// The module entry points a bundle exports: GetPluginFactory plus the platform's load/unload
// pair (InitDll/ExitDll on Windows, bundleEntry/bundleExit on macOS, ModuleEntry/ModuleExit
// on Linux), all of which the hosts call by name.
#if SMTG_OS_WINDOWS
#define KEEL_VST3_MODULE_ENTRIES()                                                                          \
    extern "C" {                                                                                            \
    SMTG_EXPORT_SYMBOL bool InitDll() { return true; }                                                      \
    SMTG_EXPORT_SYMBOL bool ExitDll() { return true; }                                                      \
    }
#elif SMTG_OS_MACOS
#define KEEL_VST3_MODULE_ENTRIES()                                                                          \
    extern "C" {                                                                                            \
    SMTG_EXPORT_SYMBOL bool bundleEntry(void*) { return true; }                                             \
    SMTG_EXPORT_SYMBOL bool bundleExit() { return true; }                                                   \
    }
#else
#define KEEL_VST3_MODULE_ENTRIES()                                                                          \
    extern "C" {                                                                                            \
    SMTG_EXPORT_SYMBOL bool ModuleEntry(void*) { return true; }                                             \
    SMTG_EXPORT_SYMBOL bool ModuleExit() { return true; }                                                   \
    }
#endif

#define KEEL_VST3_PLUGIN(ModelType)                                                                         \
    extern "C" {                                                                                            \
    SMTG_EXPORT_SYMBOL Steinberg::IPluginFactory* PLUGIN_API GetPluginFactory() {                          \
        return ::keel::formats::vst3::createFactory(::keel::formats::vst3::definitionFor<ModelType>());    \
    }                                                                                                       \
    }                                                                                                       \
    KEEL_VST3_MODULE_ENTRIES()

#define KEEL_VST3_PLUGIN_WITH_EDITOR(ModelType, EditorType)                                                 \
    namespace {                                                                                             \
    const bool keelVst3EditorRegistered = [] {                                                              \
        ::keel::formats::vst3::definitionFor<ModelType>().createEditor = &::keel::ui::makeEditor<EditorType>; \
        return true;                                                                                        \
    }();                                                                                                    \
    }                                                                                                       \
    KEEL_VST3_PLUGIN(ModelType)
