# Cross toolchain: Clang on a Windows (or any) host -> x86_64 Linux, against a Debian-style sysroot
# (glibc, libstdc++ and its GCC runtime files under usr/). scripts/linux_cross.py builds the sysroot from
# Ubuntu 24.04's packages and configures with this file; docs/BUILDING.md, "Checking the Linux build
# from Windows".
#
#   KEEL_LINUX_SYSROOT   the sysroot (cache variable or environment variable of the same name)
#   KEEL_LINUX_CLANG     the directory holding clang and clang++ (default: the ones on the PATH)
#
# It links with lld. What it builds runs only on Linux: on the host, ctest can run the checks that read
# files (the plug-in modules' export tables, the bundle layout) and nothing else.
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR x86_64)

foreach(_keel_var IN ITEMS KEEL_LINUX_SYSROOT KEEL_LINUX_CLANG)
  if(NOT ${_keel_var} AND DEFINED ENV{${_keel_var}})
    set(${_keel_var} "$ENV{${_keel_var}}")
  endif()
endforeach()
if(NOT KEEL_LINUX_SYSROOT)
  message(FATAL_ERROR "linux-clang-cross: set KEEL_LINUX_SYSROOT (scripts/linux_cross.py sysroot makes one)")
endif()
set(CMAKE_SYSROOT "${KEEL_LINUX_SYSROOT}")
if(KEEL_LINUX_CLANG)
  # The host's suffix: CMAKE_EXECUTABLE_SUFFIX is the target's, empty for Linux.
  set(_keel_exe "")
  if(CMAKE_HOST_WIN32)
    set(_keel_exe ".exe")
  endif()
  set(CMAKE_C_COMPILER "${KEEL_LINUX_CLANG}/clang${_keel_exe}")
  set(CMAKE_CXX_COMPILER "${KEEL_LINUX_CLANG}/clang++${_keel_exe}")
else()
  set(CMAKE_C_COMPILER clang)
  set(CMAKE_CXX_COMPILER clang++)
endif()
set(CMAKE_C_COMPILER_TARGET x86_64-linux-gnu)
set(CMAKE_CXX_COMPILER_TARGET x86_64-linux-gnu)
foreach(_keel_kind IN ITEMS EXE SHARED MODULE)
  set(CMAKE_${_keel_kind}_LINKER_FLAGS_INIT "-fuse-ld=lld")
endforeach()
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
# try_compile projects read the toolchain file again, without the cache.
set(CMAKE_TRY_COMPILE_PLATFORM_VARIABLES KEEL_LINUX_SYSROOT KEEL_LINUX_CLANG)
