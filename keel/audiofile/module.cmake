# ole32 is COM, which the compressed containers' decoder joins or starts (src/windows). Media
# Foundation itself is loaded at run time and never linked: a Windows "N" edition has none until its
# Media Feature Pack is installed, and a link against it would stop every Keel plug-in loading there
# (docs/AUDIO_FILES.md, "Compressed audio through the operating system"). Only libraries whose DLLs
# every Windows has belong on this line.
keel_add_module(audiofile DEPENDS base audio WINDOWS_LIBS ole32)

# dr_flac is an implementation detail of the FLAC decoder: PRIVATE, so its header never reaches a
# public interface or a consumer (docs/DEPENDENCIES.md).
target_link_libraries(keel_audiofile PRIVATE keel::dr_flac)

# The fuzz seeds are one real file per container; the tests read them, so a seed that stopped
# parsing cannot sit in the corpus unnoticed (docs/TESTING.md).
if(TARGET keel_audiofile_tests)
  target_compile_definitions(keel_audiofile_tests
    PRIVATE "KEEL_AUDIOFILE_SEED_DIR=\"${KEEL_ROOT}/tests/fuzz/corpus/audiofile\"")
  # The compressed-audio tests reach the system decoder's test hooks in src/, and write their files
  # with Media Foundation's own encoders. Those are loaded at run time too, so the test executable
  # links no Media Foundation import library, and a library that started importing one would fail
  # this link. mfuuid is a static library of GUIDs with no DLL behind it.
  target_include_directories(keel_audiofile_tests PRIVATE "${KEEL_ROOT}/keel/audiofile/src")
  if(WIN32)
    target_link_libraries(keel_audiofile_tests PRIVATE mfuuid)
  endif()
endif()
