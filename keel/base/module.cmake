keel_add_module(base WINDOWS_LIBS avrt synchronization)

# The version the root CMakeLists.txt parsed out of keel/base/platform.hpp, handed back to
# version_test.cpp so it can check that the parse and the macros still agree (docs/SDK.md §5).
if(TARGET keel_base_tests)
  target_compile_definitions(keel_base_tests PRIVATE
    KEEL_CMAKE_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
    KEEL_CMAKE_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    KEEL_CMAKE_VERSION_PATCH=${PROJECT_VERSION_PATCH}
    KEEL_CMAKE_PROJECT_VERSION="${PROJECT_VERSION}")
endif()
