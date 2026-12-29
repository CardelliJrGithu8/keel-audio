# The Windows installer and its tests (docs/INSTALLER.md). The programs come from the helper the
# installed SDK uses, so a product built against the SDK packages with the same Setup program.
if(NOT WIN32)
  return()
endif()

keel_add_installer_tools()

if(KEEL_BUILD_TESTS)
  keel_add_test(keel_installer_tests SOURCES tests/installer_test.cpp DEPENDS keel_installer_core)
  # The end-to-end cases run this configuration's real programs.
  add_dependencies(keel_installer_tests keel_installer_stub keel_pack)
  target_compile_definitions(keel_installer_tests PRIVATE
    "KEEL_INSTALLER_STUB_PATH=\"$<TARGET_FILE:keel_installer_stub>\""
    "KEEL_PACK_PATH=\"$<TARGET_FILE:keel_pack>\"")
endif()
