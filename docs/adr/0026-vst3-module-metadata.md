# ADR-0026 — Generate VST3 module metadata from the built factory

Status: accepted (M54, first slice; 2026-09-11)
Amends: ADR-0010 (format adapters), ADR-0024 (installed SDK).

## Context and primary sources

M54 includes bundle metadata among several independent format improvements. A product already has
one identity in `processor::Spec`, translated by `formats/vst3` into factory metadata. A second
editable product manifest would risk disagreeing with the factory, especially for class IDs,
Unicode text and the fixed string capacities of the ABI.

The [official module metadata specification](https://steinbergmedia.github.io/vst3_dev_portal/pages/Technical%2BDocumentation/VST%2BModule%2BArchitecture/ModuleInfo-JSON.html)
and [bundle layout](https://steinbergmedia.github.io/vst3_dev_portal/pages/Technical%2BDocumentation/Locations%2BFormat/Plugin%2BFormat.html)
were checked on 2026-09-11. They place the file under `Contents/Resources` and define its factory
and class fields. The boundary types are the vendored `pluginterfaces` 3.8.1 build 84; no external
framework or SDK hosting implementation was used as a code template.

## Decision

Build one `keel_vst3_info_tool` per consumer project. After linking a bundle, run this small native
Windows host against that binary and write `moduleinfo.json`. The tool links the existing state
JSON codec and VST3 interface library; it does not need the full SDK, the offline renderer,
example products or an external executable download. Its source is installed in the Keel SDK.

Query `IPluginFactory3` for the Unicode class fields and `IPluginFactory` for factory fields.
Require the single product class Keel currently exposes. Format the CID with `FUID::toString`,
preserving the canonical identity despite Windows COM byte ordering. Use the class version for
the module version, and the binary basename for the module name. Keep metadata strings within
the factory's actual ABI contract. Reject invalid encodings. Omit compatibility claims and emit
an empty snapshots array until those features have explicit product definitions.

The tool creates no processor or editor. Each invocation pairs initialization/finalization and
releases the factory before unloading. It atomically replaces complete output and leaves equal
content alone. `--check` detects missing or different canonical metadata without writing it.

The CMake helper declares the JSON as a link byproduct and the generator executable as a link
dependency. Building an individual target therefore generates its metadata, deletion recovers
on the next Ninja build, and a changed generator regenerates the file. Tests enabled on a product
register a factory/metadata consistency check. Packaging already traverses the bundle resources.

## Alternatives and limits

- Parsing C++ declarations at configure time would not reliably reflect computed specifications.
- Linking a second copy of each model into a metadata executable would duplicate product setup
  and would still need tests showing agreement with the actual binary.
- Depending on Steinberg's external moduleinfotool at build time would add a separately installed
  tool to every external SDK consumer. Its validation remains useful independent evidence when available.

Loading a plug-in runs its module initializers, so this helper is for the product being built;
it is not an isolation boundary for arbitrary untrusted plug-ins. Metadata generation currently
requires native Windows execution and `KEEL_VST3_MODULEINFO` defaults on only there. Cross-builds
must explicitly disable it and generate metadata on the target machine. Other M54 extensions,
replacement-class IDs, snapshots and macOS/Linux loaders remain separate work.

## Verification

A fixture aborts if a processor is constructed; successful metadata generation proves discovery
does not instantiate it. Python independently parses the JSON and checks stable IDs, Unicode,
escaping, ABI truncation, categories, flags and version. Negative cases exercise missing/stale
files, failed loads/writes, preservation of existing output and no-op timestamps.

The SDK smoke leg builds an external effect and instrument in Guarded and Release, checks their
metadata against their factories, deletes only the generated metadata and rebuilds each plug-in
target to prove recovery, then verifies the JSON is included in release archives. Full build/test
results and external-tool limitations are recorded in docs/SDK.md. A separate installed-SDK
single-config build disables tools and tests and builds only its VST3 target. The clang-cl ASan
build step explicitly selects LLVM's runtime before loading the generated executable and plug-in.
