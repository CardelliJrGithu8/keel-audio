// Keel's version has one source: the KEEL_VERSION_* macros in keel/base/platform.hpp. The root
// CMakeLists.txt parses that header to give project() its VERSION, and everything else derives from
// there - the CMake package version, the SDK's VERSION file, and the find_package(Keel <major.minor>)
// that `keel new` scaffolds into a product.
//
// Nothing in C++ can see that parse, so these tests close the loop from the other side: the build
// hands the parsed numbers back as KEEL_CMAKE_VERSION_* and they must be the macros they came from.
// The test fails if the parse silently stops matching (a reformatted #define, a second definition,
// a literal version put back into project()), which is the one way the single source can come apart
// without anyone noticing - and it matters because keel::presets stamps frameworkVersion from these
// macros into every preset a user saves.

#include <keel/base/platform.hpp>
#include <keel/testing/test.hpp>

#include <string>
#include <string_view>

#if !defined(KEEL_CMAKE_VERSION_MAJOR) || !defined(KEEL_CMAKE_VERSION_MINOR) \
    || !defined(KEEL_CMAKE_VERSION_PATCH) || !defined(KEEL_CMAKE_PROJECT_VERSION)
#error "keel/base/module.cmake must define KEEL_CMAKE_VERSION_* on keel_base_tests"
#endif

KEEL_TEST(version_macros_are_what_cmake_parsed_from_the_header) {
    KEEL_CHECK_EQ(KEEL_VERSION_MAJOR, KEEL_CMAKE_VERSION_MAJOR);
    KEEL_CHECK_EQ(KEEL_VERSION_MINOR, KEEL_CMAKE_VERSION_MINOR);
    KEEL_CHECK_EQ(KEEL_VERSION_PATCH, KEEL_CMAKE_VERSION_PATCH);
}

KEEL_TEST(cmake_project_version_reads_back_as_major_minor_patch) {
    // PROJECT_VERSION as a whole string, so a fourth component or a tweak appended by project()
    // shows up here rather than in a product's find_package() line.
    const std::string expected = std::to_string(KEEL_VERSION_MAJOR) + "." + std::to_string(KEEL_VERSION_MINOR)
                                 + "." + std::to_string(KEEL_VERSION_PATCH);
    KEEL_CHECK_EQ(std::string_view{KEEL_CMAKE_PROJECT_VERSION}, std::string_view{expected});
}
