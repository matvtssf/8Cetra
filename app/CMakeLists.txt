# The desktop application.
#
# This is the only platform-specific directory in the tree. Everything it draws comes from
# akseq_core, which stays portable, so replacing this shell later is a contained job.

# THE AUDIO BACKEND IS ADDED BY THE TOP-LEVEL CMakeLists, NOT HERE.
#
# It used to be `add_subdirectory(audio)` on this line, and that created a real bug the moment the Win32
# shell was retired (docs/17 phase Q7): `akseq_audio` would vanish with `app/`, and `ui/CMakeLists.txt`
# links it only `if(TARGET akseq_audio)` — so the Qt shell linked cleanly, reported a clean build, and
# played NOTHING. A silent fallback is the worst failure shape: every check passed.
#
# So ownership moved up: the backend belongs to the project's audio, not to one shell. See the top-level
# file for the guard (`AKSEQ_NO_AUDIO`) that used to live here.
#
# WHAT THIS FILE IS NOW: the retired Win32/GDI shell, built only under -DAKSEQ_BUILD_WIN32_SHELL=ON.

add_executable(akseq WIN32 main.cpp)

target_link_libraries(akseq PRIVATE akseq_core user32 gdi32 ole32 shell32)
# ole32/shell32 are for the folder picker: IFileOpenDialog, so a collection can be chosen from the UI.

# With a backend present the app plays through it; without one it still runs, drives the same
# Player silently, and says so in the transport bar. The define is what selects the path.
if(TARGET akseq_audio)
  target_link_libraries(akseq PRIVATE akseq_audio)
  target_compile_definitions(akseq PRIVATE AKSEQ_HAS_AUDIO=1)
  message(STATUS "akseq: app will play audio through akseq_audio")
else()
  message(STATUS "akseq: no audio backend target; app will run silent")
endif()

if(MSVC)
  target_compile_options(akseq PRIVATE /W4 /permissive-)
else()
  target_compile_options(akseq PRIVATE -Wall -Wextra -Wpedantic)
endif()
