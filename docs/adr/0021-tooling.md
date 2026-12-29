# ADR-0021 — Tooling: a Python command line over C++ tools, products as first-class build trees

Status: Accepted (2026-09-05, M15)

## Context

ROADMAP M15 asks for the tooling a product team needs every day: scaffolding, a profiler, an
allocation tracer, parameter export and a preset schema, resource embedding, packaging, benchmark
runs against the baselines, and a documentation site. The framework's rules constrain the answer:
no ecosystem helper libraries in shipped code (ADR-0012), realtime measurements must come from
the same code paths the products run (ADR-0016), and Python is allowed for tooling only. The
existing tools were `keel-render` (the offline host and validator), `scripts/validate_clap.py`,
`scripts/validate_vst3.py`, `benchmarks/bench_compare.py` and `scripts/embed_binary.py`, each with
its own flags and none aware of a product's layout.

## Options

A. **One Python front door (`keel`) over the C++ tools.** The CLI resolves the build tree and
   configuration, generates scenarios, runs `keel-render`, the validators and the benchmark
   executables, and formats their JSON. Measurement and checking stay in C++.
B. **A single C++ `keel` binary.** Everything in one executable; needs the build tree of every
   product linked in, and re-implements what Python already does for zips, JSON, HTML and text.
C. **CMake targets only** (`cmake --build --target validate-tape-delay`). No new program, but no
   reports, no scenario generation, and every product's CMake grows the same boilerplate.

## Decision

Option A, with these shapes:

- `tools/keel/` (standard library only, Python 3.11+): `keelcli.main` dispatches to one module per
  command; `common.py` owns the build-tree and configuration resolution; launchers in `bin/`.
  The CLI never touches audio: `keel-render` grew `--params [--json|--md|--schema]`,
  `--stats-json <file>` and `--trace [<n>]` for it, and the standalone apps `--profile`.
- **Products** live under `products/<snake>/` with their own `CMakeLists.txt`, picked up by a glob
  in the root build after the format adapters and the app shell, before the tools.
  `keel_register_render_model()` records each product's registration function in global
  properties; `tools/CMakeLists.txt` generates `product_models.cpp` and links the libraries, so
  one `keel-render` knows every product of the tree. The templates are the examples' shape
  (static table and spec, the control grid rule, a plan-independence test) reduced to two
  parameters, so that what a new product inherits is the discipline rather than a signal path.
- **Profiler**: the block statistics `render::RenderStats` already computed, written as JSON;
  the live overlay is the window title (no layout, works with every editor) plus a headless line,
  both from the `deadlines` feed the standalone host publishes per block.
- **Tracer**: the realtime guard's handler replaced by a capturing one (reports with frames into a
  preallocated buffer, an atomic count), deduplicated by frames and symbolised with DbgHelp after
  the render; Guarded builds only, exit 5 on any report.
- **Preset schema**: JSON Schema 2020-12 generated from the parameter table and the state schema
  (`parameters` object with per-id numbers and enums; the module child with its `version`).
- **Resources**: `keel embed` generates a sorted table with a binary-search `find()`;
  `keel_embed_resources()` runs it at build time.
- **Docs site**: an in-house Markdown renderer (the subset the documents use) rather than a
  generator dependency; the output is plain HTML with inline CSS.

## Consequences

- One vocabulary (`--build-dir`, `--config`, model names from the registry) across every tool;
  the build tree layout (`<build>/<subdir>/<Config>/`) is a contract the CLI encodes in one place.
- Python is required to scaffold, validate, profile and package, as it already was for the
  layering check and the benchmark comparison. Products ship nothing from it.
- Every product is a build tree of its own, so its tests and benchmarks join `ctest` and
  `keel bench` without registration; `keel-render` grows by one registration line per product.
- The templates are a maintenance surface: a change to the model concept or the test harness must
  be mirrored there, which `keel_cli_tests` (scaffold, no leftover placeholders) and the
  scaffold-and-build check in docs/TOOLING.md guard.
- The Markdown renderer covers the documents' subset only; a construct outside it renders as
  text, which `keel docs` makes visible immediately.

## Revisit when

- macOS and Linux packaging (M11, M14) need signing, notarisation and installers: `keel package`
  gains platform steps or hands over to platform scripts.
- A product needs resources larger than a few megabytes: the table stays, the generator switches
  to an object-file emitter to keep compile times flat.
- The documents outgrow the renderer's subset (footnotes, math): adopt a generator as a
  documentation-only tool under `%LOCALAPPDATA%\keel-tools\` rather than extending the renderer.
