# Keel — Building

Status: M1 (2026-09-03). Verified on Windows 11 with MSVC 19.44 and clang-cl (LLVM 22.1.8). macOS and Linux presets exist but have not been exercised yet.

## Prerequisites

| Platform | Required | Notes |
|---|---|---|
| All | CMake ≥ 3.28, Ninja, Python 3.11+ | Python runs the layering check, benchmark comparison and packaging scripts; it is never a runtime dependency |
| Windows | Visual Studio 2022 Build Tools (17.10+) with the "Desktop development with C++" workload | Includes CMake and Ninja under `Common7\IDE\CommonExtensions\Microsoft\CMake` |
| Windows, optional | LLVM 20+ (`winget install --id LLVM.LLVM --exact`) | Provides clang-cl for the function-effects analysis leg; the installer does not modify PATH, `scripts\win-env.cmd` adds it |
| macOS | Xcode 15+ command-line tools; LLVM 20+ from Homebrew for the sanitizer legs | Deployment target 13.3 |
| Linux | GCC 13+ or Clang 18+ (20+ for RealtimeSanitizer), glibc 2.31+ | |

## Configure, build, test

Every workflow goes through `CMakePresets.json`.

```bash
cmake --preset win-msvc                    # or win-clangcl, mac, linux-gcc, linux-clang
cmake --build --preset win-msvc-guarded    # configurations: Debug, Guarded, RelWithDebInfo, Release
ctest --preset win-msvc-guarded
```

The build turns C++20 module scanning off (`CMAKE_CXX_SCAN_FOR_MODULES OFF` in the root `CMakeLists.txt`): Keel has no modules, the scan costs a pass over every source, and its dyndep step is where Ninja 1.12 asserts (`edge && !edge->outputs_ready()`) after two Ninja runs shared one build tree; never run two builds in one tree at once.

On Windows the Ninja presets need the MSVC environment. Either run them from a "x64 Native Tools Command Prompt for VS 2022", or prefix any command with the helper, which locates Visual Studio, loads `vcvars64.bat`, and puts CMake, Ninja and LLVM on PATH:

```bat
scripts\win-env.cmd cmake --preset win-msvc
scripts\win-env.cmd cmake --build --preset win-msvc-guarded
ctest --preset win-msvc-guarded
```

Tests do not need the MSVC environment; `ctest` can run directly on the build tree. The wrapper never reads standard input, so it is safe to call from scripts and CI.

The `keel` command line (`bin/keel`, `bin\keel.cmd`; docs/TOOLING.md) drives the built tools from the same tree: `keel validate`, `keel profile`, `keel trace`, `keel bench`, `keel package`; `keel new` scaffolds a product under `products/`, which the root build picks up on the next configure.

Windows build trees live under `%LOCALAPPDATA%\keel-build\<preset>` so that thousands of object files stay out of OneDrive or other folder synchronisation; other platforms build under `build/<preset>`.

## Configurations

| Configuration | Optimisation | Checks (`KEEL_ASSERT`, `KEEL_EXPECT`) | RT guard interposition | Use |
|---|---|---|---|---|
| Debug | off | on | on (checks in wrappers only; MSVC Debug is not realtime-clean because of checked iterators) | debugging |
| Guarded | full, with debug info | on | on (`operator new/delete` replacement compiled into every executable and bundle) | the configuration realtime tests are meaningful in; default for single-config generators |
| RelWithDebInfo | full, with debug info | off | off | profiling |
| Release | full | off | off | shipping |

## Sanitizers and fuzzing

`win-clangcl-asan` builds Guarded with AddressSanitizer, and `win-clangcl-fuzz` adds the libFuzzer targets (`KEEL_BUILD_FUZZERS`, Clang only), which is all that preset builds: `cmake --build --preset win-clangcl-fuzz-guarded --target keel_fuzzers`, because the coverage instrumentation every target carries in that configuration emits callbacks only libFuzzer's runtime defines on Windows, so nothing else links there. With clang-cl the compiler instruments and the runtimes are linked by name from the compiler's resource directory, found at configure time as `KEEL_CLANG_RT_DIR`: `clang_rt.asan_dynamic-x86_64.lib` with the runtime thunk that matches the CRT, and `clang_rt.fuzzer-x86_64.lib` for the fuzz executables, whose engine is built against the static CRT, which is why the fuzz preset sets `CMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded`. Sanitized builds switch the STL's container annotations off (`_DISABLE_STRING_ANNOTATION`, `_DISABLE_VECTOR_ANNOTATION`) because the prebuilt runtimes carry the opposite setting and lld-link refuses the mix. Sanitized executables and bundles load `clang_rt.asan_dynamic-x86_64.dll` from the first directory on PATH that has one, and it has to be the compiler's own (`<LLVM>/lib/clang/<version>/lib/windows`), not the copy Visual Studio's environment puts ahead of it: `keel fuzz` and `ctest` put that directory first themselves, and a sanitized program run by hand needs it prepended. See docs/TESTING.md.

## Options

| Option | Default | Meaning |
|---|---|---|
| `KEEL_BUILD_TESTS` | ON | unit, conformance and layering tests |
| `KEEL_BUILD_BENCHMARKS` | ON | benchmark executables |
| `KEEL_BUILD_EXAMPLES` | ON | the example products, their bundles and apps, and the adapter tests that drive them |
| `KEEL_BUILD_TOOLS` | ON | keel-render and the keel CLI tests; keel-render hosts the examples, so it needs `KEEL_BUILD_EXAMPLES` |
| `KEEL_BUILD_PRODUCTS` | ON | the products scaffolded under `products/` |
| `KEEL_INSTALL` | ON | the install rules and the `Keel` CMake package a product finds with `find_package(Keel)` (docs/SDK.md) |
| `CMAKE_VERIFY_INTERFACE_HEADER_SETS` | OFF | CMake's own switch: the `all_verify_interface_header_sets` target compiles every public header on its own; the SDK preset turns it on |
| `KEEL_WARNINGS_AS_ERRORS` | ON | `/WX` or `-Werror`. Clang 20+ targets get `-Wfunction-effects -Wperf-constraint-implies-noexcept` whatever this option says; with it they are errors |
| `KEEL_SANITIZE` | none | `address`, `undefined`, `address+undefined`, `thread`, `realtime` (Clang 20+, Linux/macOS) |
| `KEEL_X86_BASELINE` | v2 | `v2` (SSE4.2 baseline, AVX2 dispatched at runtime) or `v3` (AVX2 baseline, dispatch collapses) |
| `KEEL_VST3_MODULEINFO` | ON on Windows, OFF elsewhere | generate VST3 metadata from the linked binary; native Windows only, explicitly disable for cross-compilation (docs/PLUGIN_FORMATS.md §5) |

Sanitizer presets (`linux-clang-asan`, `linux-clang-tsan`, `linux-clang-rtsan`, `mac-asan`, `mac-rtsan`) are single-configuration Guarded builds.

`win-msvc-sdk` builds the installable SDK and nothing else: no tests, benchmarks, examples, tools or products, with header verification on. Installing it, and building a product against it from outside the tree, is docs/SDK.md.

## Layout and module rules

Modules live under `keel/<name>/` with `include/keel/<name>/`, `src/`, `tests/` and `bench/`; `module.cmake` declares dependencies through `keel_add_module(<name> DEPENDS ...)`. The build writes `keel_modules.txt`, and the `keel_check_layering` test verifies that every `#include <keel/...>` in a module's headers and sources stays within its declared dependencies and that the dependency graph is acyclic (docs/adr/0002). The same test fails a raw `__FILE__` in a module's or a format adapter's sources: contract checks name their file through `KEEL_CONTRACT_FILE`, which names no path in a shipped build (docs/SDK.md).

## Floating-point contraction

No compiler may fuse a multiply and an add on its own: GCC and clang get `-ffp-contract=off`, clang-cl `/clang:-ffp-contract=off`, and MSVC does not contract under `/fp:precise`. A kernel that wants a fused multiply-add calls `simd::fma` explicitly. Two code paths that must agree bit for bit (the grain kernels' lanes and their sparse edition, docs/GRAINS.md §5) rely on this; clang-cl contracting one of them broke the grain engine's block-plan invariance test on that compiler alone (M21).

## Toolchain notes

- Exceptions and RTTI are disabled everywhere (docs/adr/0001, 0015); CMake's default `/EHsc` is removed for MSVC.
- clang-cl accepts the Clang warning flags directly; Clang-only codegen flags are passed with the `/clang:` prefix.
- `KEEL_RT` expands to `[[clang::nonblocking]]` on Clang and to nothing elsewhere; a clang-cl or Clang build with `-Wfunction-effects` is the compile-time verification leg (docs/REALTIME_SAFETY.md, layer L2), and `-Wperf-constraint-implies-noexcept` holds every definition carrying `KEEL_RT` to `noexcept` (RS-7; measured with clang-cl 22.1.8, NOT VERIFIED on Clang 20). `keel_target_defaults` adds both, and `cmake/keel_options.cmake` is installed with the SDK, so a product built against an installed SDK gets them too. MSVC builds rely on the RT guard and the conformance tests.
- Under Git Bash, `vcvars64.bat` emits harmless "not recognized" messages because the shell sets `NoDefaultCurrentDirectoryInExePath`; `win-env.cmd` silences them and verifies the toolset variables instead.

## Checking the Linux build from Windows

The GNU-frontend warning set (`-Wsign-conversion`, `-Wdouble-promotion`, `-Wshadow`,
`-Wnon-virtual-dtor` and the rest, with `-Werror`) applies on Linux and macOS but not to clang-cl,
and no Linux machine or hosted runner had built Keel before 2026-12-14. KR-05 found it did not
build there. Two checks catch that from this machine, and neither runs anything on Linux.

**Clang against Ubuntu's libraries.** This check builds and links everything, plug-in modules
included, but runs nothing.

```
python scripts/linux_cross.py sysroot D:\keel-tools\ubuntu-24.04-sysroot
python scripts/linux_cross.py build --sysroot D:\keel-tools\ubuntu-24.04-sysroot --build-dir D:\keel-tools\build\linux --clang D:\keel-tools\llvm-18.1.8\bin
```

- The first command makes an Ubuntu 24.04 sysroot (glibc 2.39, libstdc++ 13) from the archive's
  packages, each checked against the suite index's SHA-256.
- The second configures with `cmake/toolchains/linux-clang-cross.cmake`, builds with warnings as
  errors, and runs the tests that only read files: every module's export table and the VST3
  bundle layout (docs/PLUGIN_FORMATS.md).
- `--clang` names any Clang with `lld`. Clang 18 is what Ubuntu 24.04 ships, and it is the one
  that found the `OwnedFunction` constraint recursion; LLVM's Windows release
  `clang+llvm-18.1.8-x86_64-pc-windows-msvc` provides it.
- `--config Release` builds the other configuration. `--products` adds `products/`, which on
  2026-12-14 still failed there on `-Wdouble-promotion`.

**GCC 13 through MinGW.** GCC's warnings differ from Clang's, so this check compiles with
WinLibs' GCC 13.3. Configure with that compiler's `bin` first on the PATH, and with
`-DKEEL_BUILD_PRODUCTS=OFF -DKEEL_BUILD_UI=OFF -DKEEL_VST3_MODULEINFO=OFF`. Its target is Windows,
so these failures are its own and are not the Linux build's:

- `thread_windows.cpp` and `wasapi_backend.cpp` use APIs that MinGW's headers lack;
- the installer and `job_pool.cpp`'s `constinit` pool fail because MinGW's `std::mutex` is not
  constexpr;
- `stream_sampler_test.cpp` names a variable `signal`, which collides with MinGW's `signal()`.

Everything else it reports applies on Linux.

Two GCC warnings are handled rather than fixed, each with its reason at the place it applies:

- **`-Wnull-dereference` is off for GCC.** It is computed after inlining, and GCC 13 at `-O2`
  reported 50 "potential" nulls: after emptiness checks, through trivial getters, and inside
  libstdc++'s `<variant>`, `<vector>` and `<string>`. None could happen. Clang's version stays on.
- **`-Wnon-virtual-dtor` is silenced around the two VST3 adapter classes.** The VST3 interfaces
  are COM-style, and these objects are destroyed only through their own reference count.

These checks prove that Keel compiles and links for Linux. They do not prove it runs there: a
claim about Linux behaviour needs a run on Linux.
