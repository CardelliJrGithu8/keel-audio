# ADR-0024 — The installed SDK: one set of helpers, a package without side effects, configurations that pair exactly

Status: accepted (M49, 2026-09-10)
Supersedes: nothing. Amends: ADR-0013 (the build now installs and exports), ADR-0021 (`keel new --external`).

## Context

An external review against JUCE 9.0.2 (docs/JUCE_ADVANCEMENT_REVIEW.md, P0) found that Keel could not
be used without working inside its checkout: there was no `install()` or `export()` rule anywhere, and
`keel new` scaffolded products under `products/` by construction. Verified before acting on it — the
only `EXPORT` in the build was `CMAKE_EXPORT_COMPILE_COMMANDS`.

A source tree gives a product five things for free, and an installed SDK has to carry each of them
explicitly:

1. The headers and the static libraries, per configuration.
2. The helpers a product calls — `keel_add_clap_plugin`, `keel_add_vst3_plugin`,
   `keel_add_standalone_app`, `keel_add_test`, `keel_embed_resources` — which named their templates
   and sources through `KEEL_ROOT`.
3. Files compiled *into* the product's own targets: the bundle entry templates, the standalone main,
   the test and benchmark mains, and the realtime guard's replacement `operator new`.
4. The keel command line, because `keel_embed_resources` runs `keel embed` at build time.
5. The vendored libraries. A static library's private dependency still has to reach the final link,
   so they must be exported; their headers must not reach a product, because every one of them sits
   behind a Keel interface (docs/DEPENDENCIES.md) — except the CLAP and VST3 interfaces, which a
   bundle's entry point compiles against in the product's own build.

Reading the code found constraints that decided the design more than any preference did:

- **Configurations must pair exactly.** `KEEL_GUARDED` and `NDEBUG` select `KEEL_CHECKS_ENABLED` in
  `keel/base/platform.hpp`, which changes the body of every inline function that checks a contract.
  A Guarded product linking Release libraries is a one-definition-rule violation that links cleanly,
  not merely a mismatch the linker catches.
- **The SIMD baseline is part of the headers.** `KEEL_SIMD_BASELINE_AVX2` changes `kNativeLanes` in
  `keel/simd/vec.hpp`.
- **The runtime library is part of every object.** M41 made every artifact link the static CRT.
- **Two public headers include the plug-in ABIs** (`keel/formats/clap/plugin.hpp` includes
  `<clap/clap.h>`, the VST3 adapter `pluginterfaces/base/funknown.h`); unavoidable, since the entry
  macros expand in product code.
- **Some public headers refuse to compile alone, by design.** Two kernel headers
  (`keel/dsp/detail/envelope_lane_kernels.hpp`, `voice_lane_kernels.hpp`) `#error` outside a unit
  compiled by `keel_add_simd_kernels`, and three SIMD headers (`keel/simd/vec_x86.hpp`,
  `vec_neon.hpp`, `vec_pair.hpp`) specialise templates that `vec.hpp` declares before including them.
  A rule by file name would not have found them: the first draft excluded every
  `detail/*_kernels.hpp` from verification, which hid `fft_kernels.hpp` and `mod_kernels.hpp` — both of
  which compile alone, and one of which a public header includes — and missed the three `vec_` headers
  altogether. Only compiling every header, and then reading why five of them failed, found the set.
- **`keel-render` includes the example products directly** (`tools/render/main.cpp`), so it cannot
  ship in an SDK that leaves the examples out.
- **MSVC cannot trim `__FILE__` with a documented flag.** Probed on cl 19.44: the undocumented
  `/d1trimfile` left the full source path in the object; clang-cl's `-fmacro-prefix-map` removed it.

## Decision

**1. One set of helpers, two homes.** The helper files install unchanged. Everything they compile into
a product is found through global properties — `KEEL_SDK_GUARD_SOURCE`, `KEEL_SDK_TEST_MAIN`,
`KEEL_SDK_BENCH_MAIN`, `KEEL_SDK_CLAP_ENTRY_TEMPLATE`, `KEEL_SDK_VST3_ENTRY_TEMPLATE`,
`KEEL_SDK_APP_MAIN_TEMPLATE`, `KEEL_SDK_CLI`, `KEEL_SDK_CLI_DEPENDS` — which the root `CMakeLists.txt`
sets to the tree's files and `KeelConfig.cmake` to the installed copies. Global properties rather than
variables because a function reads variables from its caller's scope, and a helper called from a
product's subdirectory must still find them. The test and benchmark helpers moved into
`cmake/keel_targets.cmake` so that the file an SDK installs does not also carry `keel_add_module`.

Rejected: a consumer-side copy of the helpers (two copies drift, and the first product to hit the
difference finds it); a superbuild in which the tree consumes its own export (every developer build
pays an install step to prove something the SDK leg proves once).

**2. Finding the package changes nothing project-wide.** `find_package(Keel)` defines the targets and
the helpers. The project-wide settings — C++20, hidden visibility, no `/EHsc`, the configurations, the
runtime library — are `keel_configure_project()`, which the tree calls on itself and a product calls
explicitly. `keel_target_defaults()` makes a target compatible on its own against an installed SDK: it
sets `MSVC_RUNTIME_LIBRARY` to the SDK's, maps every installed configuration to itself with
`MAP_IMPORTED_CONFIG_<CONFIG>` (and RelWithDebInfo and MinSizeRel to Release, which the libraries
cannot tell apart from it), and defines `KEEL_SDK_UNSUPPORTED_CONFIGURATION` in any other
configuration, which `platform.hpp` turns into an `#error` that names the fix.

Rejected: applying the project settings inside `find_package` — a package that rewrites
`CMAKE_CONFIGURATION_TYPES` behind a developer's back is a surprise no other package makes. Rejected:
trusting CMake's fallback when a product's configuration has no exact match — it picks the first
imported configuration it has, which is exactly the silent Guarded-against-Release link above.

**3. Public headers are file sets.** `keel_add_module` declares a module's headers as its `HEADERS`
file set, which gives the right include path in the build tree and in the SDK from one declaration,
installs with the target, and lets `CMAKE_VERIFY_INTERFACE_HEADER_SETS` compile every header on its
own. A header that is not meant to — a fragment another header includes after declaring what it
specialises, or a kernel header for per-target units — says so on a line of its own near its top,
`// keel:fragment <keel/simd/vec.hpp>` or `// keel:fragment keel_add_simd_kernels`, and goes into a
second set, `fragments`, installed but excluded from verification through
`INTERFACE_HEADER_SETS_TO_VERIFY`. The exception is checked rather than trusted: `sdk_audit.py` fails
a fragment included by anything but the header it names, or a kernel fragment included by any
installed header. The first verification run found three fragments nobody had marked — `vec_x86.hpp`,
`vec_neon.hpp` and `vec_pair.hpp`, whose comments each already said "included by vec.hpp only" — which
is precisely a rule that lived in prose and needed to become a checked one.

Rejected: `$<BUILD_INTERFACE>`/`$<INSTALL_INTERFACE>` include directories with `install(DIRECTORY)`.
It works, but it verifies nothing, and a directory copy installs whatever is in the directory rather
than what a target declares.

**4. Vendored libraries export link-only; the two ABIs install apart.** yyjson, stb, dr_flac,
FreeType, HarfBuzz and the embedded Inter face export as targets with build-interface include
directories only, so they reach a product's link line and never its include path. The CLAP and VST3
interface headers install under `include/keel-third-party/clap` and `include/keel-third-party/vst3`,
on the include path of `keel::clap_headers` and `keel::vst3_interfaces` alone, so they cannot collide
with a product's own copy of either.

**5. What a product must match is recorded and checked when it finds the package.** The compiler
(a different compiler warns that the combination is untested; an older MSVC toolset than the SDK's is
an error, since an MSVC link needs a toolset at least as new as any that compiled an object in it),
the x86 baseline (an error if the product's differs), the runtime library (applied), and the
configurations — read from `IMPORTED_CONFIGURATIONS` of the exported targets rather than recorded at
configure time, because a prefix holds whichever configurations were installed into it.

**6. `SameMinorVersion`.** Within 0.x a minor version is where incompatible changes are allowed, so a
product asking for 0.1 accepts 0.1.z and nothing newer.

**7. `keel new --external` from the same templates.** Two new template blocks, `{{#EXTERNAL}}` and
`{{#IN_TREE}}`, give the external project its preamble — `project()`, `find_package(Keel <major.minor>)`,
`keel_configure_project()`, the test option — ahead of the very same targets. The CLI test asserts that
from the first target onward the two `CMakeLists.txt` files are the same text, so a second template
system cannot creep in unnoticed.

**8. Two audits.** `keel_check_install`, in every build leg, installs that leg's configuration to a
scratch prefix with a space in its path and runs `scripts/sdk_audit.py install`: no installed text file
names the source tree, the build tree or the prefix itself; every include in an installed header
resolves inside the SDK; no vendored header reaches a public interface, and the ABIs only from the
adapters' headers; the notices point at licence texts that are installed. The SDK leg,
`scripts/sdk_smoke.py`, does the whole thing from outside the tree (docs/SDK.md §7).

## Consequences

- Developer builds are unchanged in what they build; `KEEL_BUILD_EXAMPLES`, `KEEL_BUILD_TOOLS` and
  `KEEL_BUILD_PRODUCTS` let a build leave those parts out, and `win-msvc-sdk` is the preset that does.
- A product built against a Guarded-and-Release prefix cannot build Debug; it gets a compile-time
  error saying why, instead of a link error or a quiet ODR violation.
- External products get tests, benchmarks, bundles and the app, but not `keel validate`, `profile`,
  `trace` or `params`: those drive `keel-render`, which hosts the examples by name. Restructuring it
  to register the examples the way products register is the next developer-experience item.
- No binary ABI is promised: the libraries are static and must be rebuilt with a compatible toolset
  for every SDK release (docs/SDK.md §5).
- A Guarded artifact carries machine paths, and it is measured rather than guessed: per bundle, 24 ASCII
  and 32 UTF-16 copies of the Keel source path and 7 or 8 of the SDK prefix — `__FILE__` in Keel's
  checks, the vendored C libraries' `assert()` (Guarded compiles them without `NDEBUG`), and installed
  headers compiled in the product's build. A Release artifact carries none, and the SDK leg holds it to
  that (docs/SDK.md §7).
- The first SDK leg's own audit was wrong before the product was: `sdk_audit.py binaries` took
  `--forbid` as a list, which swallowed the file arguments, so the Release audit never ran and the leg
  reported an argument error as a finding. `--forbid` now takes one path per flag.
