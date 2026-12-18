# ADR-0022 — Presets: the state envelope as the file, a per-user library, a bar every editor gets

Status: Accepted (2026-09-05, M16)

## Context

The v1.0 gate (docs/ROADMAP.md) wants a scaffolded product "with UI, parameters, presets and
modulation". Before M16 Keel had the format (`state::Preset`, the `keel-preset` envelope with
metadata and module trees, JSON and binary codecs), the instance state round trip through
`Instance::save/load` with state contexts, and the adapters' state extensions, but no notion of
a preset *file* a product ships or a user keeps, no way to load one from the editor or the
standalone app, and nothing a host could ask the plugin to load. Products written on Keel would
each have invented their own.

## Options

A. **A framework library over the existing envelope**: factory presets embedded through
   `keel embed`, user presets as files under the platform's per-user data directory, loading and
   saving through the instance, a small bar for editors, the CLAP preset-load extension.
B. **Host-only presets**: rely on the DAWs' preset browsers over the state extensions; the
   standalone app and the editor get nothing.
C. **Full host integration now**: CLAP preset discovery and VST3 program lists in addition to A.

## Decision

Option A, with these shapes:

- **The file is the envelope** already defined by the `state` module, with the instance's state
  tree as its module trees; pretty JSON by default, the binary envelope and bare instance trees
  accepted. One format for hand-written factory presets, saved user presets and host state.
  Extension `.keelpreset`, format id `keel-preset`.
- **`Instance::loadBytes()` unwraps the envelope**, so every existing loading path (host state,
  `keel-render --load-state`, sessions) loads presets without knowing about the library.
- **`presets::Library`** lists factory entries first and user files sorted by name; `current` is
  the last loaded or saved entry, `modified` is the control bridge's dirty flag (an edit since the
  last load or save). `save()` overwrites a user preset and copies a factory one; file names are
  made safe and unique rather than refused.
- **The per-user directory** is `<data>/<vendor>/<product>/Presets` from the platform's data
  directory (`%APPDATA%`, `~/Library/Application Support`, `$XDG_DATA_HOME`), created on first use.
- **The bar owns its library** (`ui::PresetBar`), so the library and the widgets share the
  scene's lifetime and the bar can hear the library and the value store safely.
- **CLAP `clap.preset-load`** loads file locations only and reports to the host; plugin
  (embedded) locations stay with the product's bar until preset discovery exists.
- **The templates** ship two factory presets and the bar, and their models carry a modulation
  matrix with one LFO (the gate's "modulation"), saved in the state and so in presets.

## Consequences

- One preset workflow across the standalone app (`--preset`), the editor (the bar), the offline
  host and the plugin hosts; a preset saved anywhere loads everywhere.
- `presets` is a Ring 2 module on `state`, `params` and `processor`; `ui/bind`, `app` and the
  CLAP adapter depend on it. Presets touch files and allocate: Control thread only.
- Hosts do not yet see a product's factory presets in their browsers (CLAP discovery, VST3
  program lists): deferred, listed in docs/PRESETS.md.
- The bar is deliberately minimal (previous, name, next, save, browse); the browser behind
  Browse (M18) adds the list, save as, rename and delete; categories as filters stay with products.

## Revisit when

- Real-host testing of the CLAP bundles asks for browser integration: implement preset discovery
  (a provider over the factory table and the user directory) and VST3 program lists.
- Presets need assets (samples, impulse responses): resolve `state::AssetRef` against product
  asset roots and embed small assets in the file.
- Products want more than one user directory (cloud folders, shared machines): the library takes a
  list of roots.

## Amendment (2026-09-05, M18)

The list, rename and delete deferred above arrived as `ui::PresetBrowser` over two new widgets
(`TextField`, `ListView`) and `Library::rename`. Two shapes were settled on the way: the browser
is a scrim under the scene root that the bar shows and hides rather than creates and destroys,
because an element must never be destroyed from inside its own event; and the clipboard belongs
to the scene (`SceneHost` supplies the platform's, the scene keeps a copy), so text editing works
in headless scenes and tests without a window.
