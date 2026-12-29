#pragma once

// Platform, compiler and architecture detection, plus the attribute macros used throughout Keel.
// Threads: any. Contains no code.

// ------------------------------------------------------------------------------------------------
// Operating system
// ------------------------------------------------------------------------------------------------
#if defined(_WIN32)
#define KEEL_OS_WINDOWS 1
#define KEEL_OS_MACOS 0
#define KEEL_OS_LINUX 0
#elif defined(__APPLE__)
#define KEEL_OS_WINDOWS 0
#define KEEL_OS_MACOS 1
#define KEEL_OS_LINUX 0
#elif defined(__linux__)
#define KEEL_OS_WINDOWS 0
#define KEEL_OS_MACOS 0
#define KEEL_OS_LINUX 1
#else
#error "Keel: unsupported operating system"
#endif

#define KEEL_OS_POSIX (KEEL_OS_MACOS || KEEL_OS_LINUX)

// ------------------------------------------------------------------------------------------------
// Compiler (clang-cl reports as Clang with the MSVC ABI)
// ------------------------------------------------------------------------------------------------
#if defined(__clang__)
#define KEEL_COMPILER_CLANG 1
#define KEEL_COMPILER_MSVC 0
#define KEEL_COMPILER_GCC 0
#elif defined(_MSC_VER)
#define KEEL_COMPILER_CLANG 0
#define KEEL_COMPILER_MSVC 1
#define KEEL_COMPILER_GCC 0
#elif defined(__GNUC__)
#define KEEL_COMPILER_CLANG 0
#define KEEL_COMPILER_MSVC 0
#define KEEL_COMPILER_GCC 1
#else
#error "Keel: unsupported compiler"
#endif

#if defined(_MSC_VER)
#define KEEL_MSVC_ABI 1
#else
#define KEEL_MSVC_ABI 0
#endif

// ------------------------------------------------------------------------------------------------
// Architecture
// ------------------------------------------------------------------------------------------------
#if defined(_M_X64) || defined(__x86_64__)
#define KEEL_ARCH_X64 1
#define KEEL_ARCH_ARM64 0
#elif defined(_M_ARM64) || defined(__aarch64__)
#define KEEL_ARCH_X64 0
#define KEEL_ARCH_ARM64 1
#else
#error "Keel: unsupported architecture (x86-64 or ARM64 required)"
#endif

// ------------------------------------------------------------------------------------------------
// Function and code-generation attributes
// ------------------------------------------------------------------------------------------------
#if KEEL_COMPILER_MSVC
#define KEEL_FORCE_INLINE __forceinline
#define KEEL_NOINLINE __declspec(noinline)
#define KEEL_RESTRICT __restrict
#define KEEL_UNREACHABLE() __assume(0)
#else
#define KEEL_FORCE_INLINE inline __attribute__((always_inline))
#define KEEL_NOINLINE __attribute__((noinline))
#define KEEL_RESTRICT __restrict__
#define KEEL_UNREACHABLE() __builtin_unreachable()
#endif

// ------------------------------------------------------------------------------------------------
// KEEL_NO_CONTRACT, the first statement of a function body whose arithmetic must not be fused into
// multiply-adds by the compiler, because a routine promises the same bits on every target and compiler
// (docs/BUILDING.md: Keel's own targets compile with contraction off). A header routine is inlined into
// the including file and compiled with that file's flags, which an SDK product chooses; for clang the
// pragma's scope is the compound statement it opens, so it never leaks into the includer. MSVC does
// not contract under /fp:precise, its default; /fp:fast, -ffast-math and GCC's default
// -ffp-contract=fast are outside every determinism promise Keel makes.
// ------------------------------------------------------------------------------------------------
#if defined(__clang__)
#define KEEL_NO_CONTRACT _Pragma("clang fp contract(off)")
#else
#define KEEL_NO_CONTRACT
#endif

// ------------------------------------------------------------------------------------------------
// Realtime function-effect attributes (Clang 20+; see docs/REALTIME_SAFETY.md RS-7).
// KEEL_RT marks a function type as nonblocking; it is written after noexcept:
//     void process(Block& block) noexcept KEEL_RT;
// KEEL_BLOCKING marks the framework's own blocking primitives.
// KEEL_RT_UNSAFE_BEGIN/END suppress the analysis around three kinds of call only, each with a one-line
// justification: bounded OS calls, terminal failure paths, and the kernel wake in rt::wakeWorkers
// (RS-7 lists them). Wrap calls, never declarations: an object declared inside a region has its
// destructor exempted too, wherever it runs.
// ------------------------------------------------------------------------------------------------
#if defined(__has_cpp_attribute)
#if __has_cpp_attribute(clang::nonblocking)
#define KEEL_RT [[clang::nonblocking]]
#define KEEL_BLOCKING [[clang::blocking]]
#define KEEL_HAS_FUNCTION_EFFECTS 1
#endif
#endif
#if !defined(KEEL_RT)
#define KEEL_RT
#define KEEL_BLOCKING
#define KEEL_HAS_FUNCTION_EFFECTS 0
#endif

// ------------------------------------------------------------------------------------------------
// KEEL_DEPRECATED(message) marks a stable API kept for one release before it goes (docs/SDK.md §5).
// Products build with warnings as errors by default, and a deprecation must never stop one from
// building, so the attribute is emitted only where KEEL_WARN_DEPRECATED is defined: in Keel's own
// build (keel_target_defaults), where calling a deprecated API is an error.
//
// To find out what a product still calls, configure it with -DKEEL_DEPRECATION_SURVEY=ON, which
// lists every deprecated call in the project. Defining KEEL_WARN_DEPRECATED by hand does not: with
// warnings as errors each deprecated call is an error, so the compiler reports the ones in the file
// it is on and the build then stops at that file. Across a dozen files that is a dozen configure
// cycles, which is a different job from the survey this used to promise.
//
// The message names the replacement and its argument order, so a migration should not need this
// header open.
// ------------------------------------------------------------------------------------------------
#if defined(KEEL_WARN_DEPRECATED)
#define KEEL_DEPRECATED(message) [[deprecated(message)]]
#else
#define KEEL_DEPRECATED(message)
#endif

#if KEEL_COMPILER_CLANG && KEEL_HAS_FUNCTION_EFFECTS
#define KEEL_RT_UNSAFE_BEGIN                                                                                 \
    _Pragma("clang diagnostic push") _Pragma("clang diagnostic ignored \"-Wfunction-effects\"")
#define KEEL_RT_UNSAFE_END _Pragma("clang diagnostic pop")
#else
#define KEEL_RT_UNSAFE_BEGIN
#define KEEL_RT_UNSAFE_END
#endif

// ------------------------------------------------------------------------------------------------
// Cache line size used for false-sharing avoidance (Apple silicon uses 128-byte lines).
// ------------------------------------------------------------------------------------------------
#if KEEL_OS_MACOS && KEEL_ARCH_ARM64
#define KEEL_CACHE_LINE_SIZE 128
#else
#define KEEL_CACHE_LINE_SIZE 64
#endif

// ------------------------------------------------------------------------------------------------
// Build configuration. KEEL_GUARDED is defined by the build in the Guarded configuration;
// checks (KEEL_ASSERT, KEEL_EXPECT) are active in Debug and Guarded builds.
// ------------------------------------------------------------------------------------------------
#if defined(KEEL_GUARDED) || !defined(NDEBUG)
#define KEEL_CHECKS_ENABLED 1
#else
#define KEEL_CHECKS_ENABLED 0
#endif

#if !defined(KEEL_GUARDED)
#define KEEL_GUARDED 0
#endif

// A product built against an installed Keel SDK in a configuration the SDK has no build of
// (docs/SDK.md). Linking would mix runtime libraries at best, and at worst would link and break
// the one-definition rule, because KEEL_GUARDED and NDEBUG change inline code above. Defined by
// keel_target_defaults() for exactly those configurations.
#if defined(KEEL_SDK_UNSUPPORTED_CONFIGURATION)
#error "This configuration has no matching build in the installed Keel SDK: build Guarded or Release, or install the SDK in this configuration (docs/SDK.md)"
#endif

// ------------------------------------------------------------------------------------------------
// Version
// ------------------------------------------------------------------------------------------------
// These three macros are Keel's version. Nothing else declares it: the root CMakeLists.txt parses
// them out of this header for project(), and the CMake package version, the SDK's VERSION file and
// the find_package(Keel <major.minor>) that `keel new` writes into a product all derive from that
// (docs/SDK.md §5). Releasing a new version means editing these three lines and nothing else.
//
// They are also what keel::presets stamps into every saved preset as frameworkVersion, so a wrong
// number here is written permanently into a user's files. version_test.cpp, in keel_base_tests,
// checks that CMake's parse and these macros agree; keep each on one line, defined exactly once,
// as a plain integer.
#define KEEL_VERSION_MAJOR 0
#define KEEL_VERSION_MINOR 1
#define KEEL_VERSION_PATCH 0
