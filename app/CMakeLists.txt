# The desktop application.
#
# This is the only platform-specific directory in the tree. Everything it draws comes from
# akseq_core, which stays portable, so replacing this shell later is a contained job.

# The audio backend lives in app/audio/, owned by a separate workstream. Add it only once its
# CMakeLists exists, so this directory and the whole app build before then — and pick it up
# automatically when it lands, with no edit needed here.
#
# AKSEQ_NO_AUDIO is the escape hatch, mirroring AKSEQ_NO_CHIP: without it, a half-finished backend
# blocks the app build entirely, which is exactly how gate runs were lost earlier in this project.
option(AKSEQ_NO_AUDIO "Build the app without the audio backend" OFF)
if(NOT AKSEQ_NO_AUDIO AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/audio/CMakeLists.txt")
  add_subdirectory(audio)
endif()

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
