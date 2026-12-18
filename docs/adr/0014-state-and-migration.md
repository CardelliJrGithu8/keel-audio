# ADR-0014: Versioned state documents with migration chains

Status: Accepted (2026-09-03)

## Context

R-PARAM-04, R-SEC-01, W-08: state must survive product versions, be parsed defensively, and serve hosts (binary chunks), presets (human-readable) and diagnostics.

## Options

- **A. Opaque binary blobs per product.** Fast; versioning and migration are re-invented per product; hard to fuzz generically.
- **B. `state::Document` (typed tree) with `Schema{id, version}`, a tagged length-prefixed binary codec for host chunks, a JSON codec for presets and tools, migration chains, unknown-key preservation and bounded validation; parameters stored by string id with plain values and units.**
- **C. JSON only.** Larger host chunks; slower; still needs the schema and migration design.

## Decision

Option B. Migrations are functions from version *n* to *n+1* registered per schema; loading runs the chain and reports which steps ran; loading a newer version keeps unknown keys and warns. Blobs (samples referenced by path or hash, tables) carry declared maximum sizes. Every codec has a fuzz target; documents are validated against the parameter table and product schema before any value reaches the realtime side (through `Inbox`, never directly).

Amendment (2026-09-16): as built there is no `state::Document`; the model is `state::Tree`/`state::Value` with the `state::binary` and `state::json` codecs, `Schema{moduleId, version}` and `state::Migrations`. yyjson is confined to `keel/state/src/json_codec.cpp`, and a stored version newer than the build knows is refused with `VersionTooNew`.

## Consequences

- Preset compatibility becomes testable: a migration corpus per released version is part of the definition of done for releases.
- Some overhead versus raw blobs; negligible against host chunk sizes.
- The JSON dependency (yyjson) is confined to `state/json` and replaceable.

## Revisit when

Products need streaming state (very large sample sets), which would motivate an external-asset reference scheme beyond blobs.
