# Explicit appearance defaults

`ui::Appearance` retains automatic saving by default for existing callers. An editor can opt into explicit personal defaults with `setExplicitDefaults(true)`. Both `choose` and the native `AppearancePicker` then change only that editor's session selection. A style is kept for future instances only after `saveCurrentAsDefault(const base::NonRealtime&)` succeeds.

```cpp
appearance.setExplicitDefaults(true);
appearance.remember(nrt, interfacePreferencesFileFor(vendor, product));
appearance.offer(choices);
auto saved = appearance.saveCurrentAsDefault(nrt);
```

Retain the existing editor adapter's `rememberAppearance` wiring and per-user/per-product preference path. `Interface.json` continues to store stable appearance IDs separately from sound presets and host state. Existing valid preferences are imported. An unavailable saved ID falls back to an offered default without overwriting the preference merely on opening.

An explicit save updates only the active `appearance` or `appearanceHighContrast` slot and preserves unrelated keys. It returns actual read, decode, write, flush, close and replacement errors. Existing malformed or unreadable preferences are preserved. A uniquely created adjacent staging file is atomically renamed over the destination after writing; a failed replacement keeps the earlier destination. Successful saves notify remembered Appearance objects sharing that path in the same runtime module. Fresh instances in another module or process read the file when they remember it.

All calls and observers use the serialized control/UI thread. Scene must outlive Appearance, and Appearance must outlive its pickers. Observer callbacks must preserve participating object lifetimes and choice catalogs. Nested explicit saves return Busy until the outer save and its peer notifications finish. An unsaved session choice can remain visible independently of the persisted default.

The save sequence serializes writers within one runtime module. Separate host processes and separately linked modules do not share a read-modify-write lock; concurrent saves can replace another writer's unrelated updates. Atomic replacement does not establish power-loss durability. No work here belongs on the audio thread.

These APIs use only public framework facilities. They introduce no dependency on an external component library, product UI, sound schema or proprietary asset.
