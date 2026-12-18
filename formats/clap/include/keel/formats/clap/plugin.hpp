#pragma once

#include <clap/clap.h>
#include <keel/base/roles.hpp>
#include <keel/presets/library.hpp>
#include <keel/processor/instance.hpp>
#include <keel/processor/model.hpp>
#include <keel/processor/spec.hpp>

#include <cstring>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

// The CLAP adapter (docs/ARCHITECTURE.md §11, ADR-0010): translates the CLAP C ABI to
// processor::Instance. This header is included by exactly two kinds of translation units, the
// adapter's own and a bundle's generated entry file (formats/clap/entry.cpp.in), so the CLAP
// headers never reach product code. The adapter implements the C interfaces directly against the
// vendored headers; no helper library from the ecosystem is used.
//
// A bundle exposes one model:  KEEL_CLAP_PLUGIN(my::Model)  defines the exported `clap_entry`.
// The entry's factory advertises one descriptor built from the model's processor::Spec and
// creates plugins that own an Instance, a realtime thread context and the event streams.
//
// Threads: init/destroy/activate/deactivate, the parameter info and text calls, state and the
// port queries run on the host's main thread and take the instance's control mutex; process,
// reset and start/stop_processing run on the host's audio thread; params.flush runs on whichever
// thread the CLAP contract names (the audio thread while active, the main thread otherwise).

namespace keel::ui {
class Editor;
namespace text {
class FontLibrary;
}
} // namespace keel::ui

namespace keel::formats::clap {

using InstanceFactory = std::unique_ptr<processor::Instance> (*)(const base::NonRealtime& nrt, processor::HostLink& host);
/// Creates a product's editor for an instance (ui::makeEditor<E>); null when the bundle has no GUI.
using EditorFactory = std::unique_ptr<ui::Editor> (*)(const base::NonRealtime& nrt, processor::Instance& instance,
                                                      ui::text::FontLibrary& fonts);

/// One product model as the CLAP factory sees it: its Spec, how to create instances, and the
/// descriptor strings the host keeps pointers to for the life of the bundle.
struct Definition {
    const processor::Spec* spec = nullptr;
    InstanceFactory create = nullptr;
    EditorFactory createEditor = nullptr; ///< set by KEEL_CLAP_PLUGIN_WITH_EDITOR; enables clap.gui
    presets::FactoryPresetsFn factoryPresets = nullptr; ///< the model's factory presets, or null (docs/PRESETS.md)
    std::string versionText;
    std::vector<const char*> features; ///< null-terminated
    clap_plugin_descriptor_t descriptor{};
    std::string presetProviderId;   ///< "<spec id>.presets"
    std::string presetProviderName; ///< "<name> presets"
    clap_preset_discovery_provider_descriptor_t presetDescriptor{};
};

/// Fills `definition.descriptor` and `presetDescriptor` (and the storage they point into) from `definition.spec`.
void describe(Definition& definition);

/// The preset-discovery provider of a bundle (clap.preset-discovery-factory/2, docs/PRESETS.md §3):
/// its descriptor, and a provider over the definition's factory presets and the user's preset
/// directory; the provider frees itself through its `destroy`. Null for a foreign provider id.
[[nodiscard]] const clap_preset_discovery_provider_descriptor_t* presetProviderDescriptor(const Definition& definition);
/// A file location as CLAP hosts spell it (a leading slash before a Windows drive, forward
/// slashes) converted to what the OS opens; other paths pass through unchanged.
[[nodiscard]] std::string nativeFileLocation(const char* location);
/// The opposite: a native path in the form hosts index (a leading slash before a drive letter).
[[nodiscard]] std::string hostFileLocation(const std::string& path);
[[nodiscard]] const clap_preset_discovery_provider_t* createPresetProvider(const Definition& definition,
                                                                           const clap_preset_discovery_indexer_t* indexer,
                                                                           const char* providerId);

/// Creates the plugin object for `definition`; it destroys itself through its `destroy` callback.
/// Returns null for a missing host/factory/spec or an invalid processor Spec (including pages).
[[nodiscard]] const clap_plugin_t* createPlugin(const Definition& definition, const clap_host_t* host);

/// The instance behind a plugin created here (tests, tools); null for a foreign plugin pointer.
[[nodiscard]] processor::Instance* instanceOf(const clap_plugin_t* plugin) noexcept;

/// Instance creation for a model type: models that take the NonRealtime token (graph::PlanModel)
/// receive it, plain models are default-constructed.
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
    // Built in place: the descriptor points into the definition's own strings, so it must be
    // described after the object has reached its final (static) address, never in a temporary.
    static Definition definition;
    static const bool ready = [] {
        definition.spec = &M::spec();
        definition.create = &makeInstance<M>;
        definition.factoryPresets = presets::factoryPresetsOf<M>();
        describe(definition);
        return true;
    }();
    static_cast<void>(ready);
    return definition;
}

namespace detail {

template <processor::Model M>
bool CLAP_ABI entryInit(const char* pluginPath) {
    static_cast<void>(pluginPath);
    static_cast<void>(definitionFor<M>());
    return true;
}

template <processor::Model M>
void CLAP_ABI entryDeinit() {}

template <processor::Model M>
uint32_t CLAP_ABI factoryCount(const clap_plugin_factory_t*) {
    return 1;
}

template <processor::Model M>
const clap_plugin_descriptor_t* CLAP_ABI factoryDescriptor(const clap_plugin_factory_t*, uint32_t index) {
    return index == 0 ? &definitionFor<M>().descriptor : nullptr;
}

template <processor::Model M>
const clap_plugin_t* CLAP_ABI factoryCreate(const clap_plugin_factory_t*, const clap_host_t* host, const char* pluginId) {
    const Definition& definition = definitionFor<M>();
    if (host == nullptr || pluginId == nullptr || std::strcmp(pluginId, definition.spec->id) != 0) {
        return nullptr;
    }
    return createPlugin(definition, host);
}

template <processor::Model M>
[[nodiscard]] const clap_plugin_factory_t& factoryFor() {
    static const clap_plugin_factory_t kFactory{&factoryCount<M>, &factoryDescriptor<M>, &factoryCreate<M>};
    return kFactory;
}

template <processor::Model M>
uint32_t CLAP_ABI presetFactoryCount(const clap_preset_discovery_factory_t*) {
    return 1;
}

template <processor::Model M>
const clap_preset_discovery_provider_descriptor_t* CLAP_ABI presetFactoryDescriptor(const clap_preset_discovery_factory_t*, uint32_t index) {
    return index == 0 ? presetProviderDescriptor(definitionFor<M>()) : nullptr;
}

template <processor::Model M>
const clap_preset_discovery_provider_t* CLAP_ABI presetFactoryCreate(const clap_preset_discovery_factory_t*,
                                                                     const clap_preset_discovery_indexer_t* indexer, const char* providerId) {
    return createPresetProvider(definitionFor<M>(), indexer, providerId);
}

template <processor::Model M>
[[nodiscard]] const clap_preset_discovery_factory_t& presetFactoryFor() {
    static const clap_preset_discovery_factory_t kFactory{&presetFactoryCount<M>, &presetFactoryDescriptor<M>, &presetFactoryCreate<M>};
    return kFactory;
}

template <processor::Model M>
const void* CLAP_ABI entryFactory(const char* factoryId) {
    if (factoryId == nullptr) {
        return nullptr;
    }
    if (std::strcmp(factoryId, CLAP_PLUGIN_FACTORY_ID) == 0) {
        return &factoryFor<M>();
    }
    if (std::strcmp(factoryId, CLAP_PRESET_DISCOVERY_FACTORY_ID) == 0 || std::strcmp(factoryId, CLAP_PRESET_DISCOVERY_FACTORY_ID_COMPAT) == 0) {
        return &presetFactoryFor<M>();
    }
    return nullptr;
}

} // namespace detail

/// The entry structure for a model; KEEL_CLAP_PLUGIN places it in the exported `clap_entry`.
template <processor::Model M>
[[nodiscard]] constexpr clap_plugin_entry_t entryFor() noexcept {
    return clap_plugin_entry_t{CLAP_VERSION_INIT, &detail::entryInit<M>, &detail::entryDeinit<M>, &detail::entryFactory<M>};
}

} // namespace keel::formats::clap

#define KEEL_CLAP_PLUGIN(ModelType)                                                                                    \
    extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry = ::keel::formats::clap::entryFor<ModelType>();

/// A bundle with an editor: `EditorType` derives from ui::Editor (see keel/ui/bind/binding.hpp);
/// the translation unit must include keel/ui/bind/binding.hpp before expanding this.
#define KEEL_CLAP_PLUGIN_WITH_EDITOR(ModelType, EditorType)                                                           \
    extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry = ::keel::formats::clap::entryFor<ModelType>();       \
    namespace {                                                                                                       \
    const bool keelClapEditorRegistered = [] {                                                                        \
        ::keel::formats::clap::definitionFor<ModelType>().createEditor = &::keel::ui::makeEditor<EditorType>;         \
        return true;                                                                                                  \
    }();                                                                                                              \
    }
