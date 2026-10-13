# The Qt 6 desktop shell (docs/16-qt-migration-plan.md).
#
# This target is ADDITIVE. The Win32 shell in app/ keeps building until the Qt shell reaches parity
# (phase Q7), so the project is never without a working UI. Nothing in core/ changes for this.

find_package(Qt6 QUIET COMPONENTS Core Gui Widgets)

if(NOT Qt6_FOUND)
  message(STATUS "akseq-ui: Qt6 not found; the Qt shell is skipped (set CMAKE_PREFIX_PATH to your Qt kit)")
  return()
endif()

message(STATUS "akseq-ui: Qt ${Qt6_VERSION} at ${Qt6_DIR}")

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

add_executable(akseq-qt WIN32
  main.cpp
  theme.h
  theme.cpp
  icons.h
  icons.cpp
  shell.h
  shell.cpp
  playback.h
  playback.cpp
  arrangement_view.h
  arrangement_view.cpp
  effect_lanes_view.h
  effect_lanes_view.cpp
  effect_rack_view.h
  effect_rack_view.cpp
  playhead_overlay.h
  playhead_overlay.cpp
  timeline_scale.h
  envelope_pane.h
  envelope_pane.cpp
  instrument_panel.h
  instrument_panel.cpp
  io_dialogs.h
  io_dialogs.cpp
  keyboard_pane.h
  keyboard_pane.cpp
  knob.h
  knob.cpp
  mml_view.h
  mml_view.cpp
  modulation_dialog.h
  modulation_dialog.cpp
  sample_view_pane.h
  sample_view_pane.cpp
  song_panel.h
  song_panel.cpp
  song_list_dialog.h
  song_list_dialog.cpp
  driver_change_dialog.h
  driver_change_dialog.cpp
  new_song_dialog.h
  new_song_dialog.cpp
  insert_dialogs.h
  insert_dialogs.cpp
  reverb_dialog.h
  reverb_dialog.cpp
  aram_pane.h
  aram_pane.cpp
  export_dialog.h
  export_dialog.cpp
  piano_roll_view.h
  piano_roll_view.cpp
  mcp/akseq_debug_seams.h
  mcp/akseq_mcp.h
  mcp/akseq_mcp.cpp
)

# THE IN-APP MCP SERVER (docs/47). Winsock + std::thread rather than QTcpServer, deliberately: a Qt network
# class would add a runtime DLL that `tools/package_dist.ps1` does not ship today, and a missing runtime DLL
# means the user's dist\8Cetra\8Cetra.exe will not start — the failure docs/25 exists for. `start()` is
# inert unless `--mcp-port N` (or AKSEQ_MCP_PORT) is given, so an ordinary run opens no socket and starts no
# thread.
if(WIN32)
  target_link_libraries(akseq-qt PRIVATE ws2_32)
endif()

# The project's own WASAPI backend, not a Qt audio class: docs/03 §3.8 keeps the audio thread out of
# the toolkit's hands. Linked only when the target exists, so a build without the audio backend still
# produces a working shell.
if(TARGET akseq_audio)
  target_link_libraries(akseq-qt PRIVATE akseq_audio)
  target_compile_definitions(akseq-qt PRIVATE AKSEQ_HAS_AUDIO=1)
  message(STATUS "akseq-ui: Qt shell will play audio through akseq_audio")
else()
  message(STATUS "akseq-ui: no audio backend; the Qt shell runs silent")
endif()

target_include_directories(akseq-qt PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(akseq-qt PRIVATE akseq_core Qt6::Core Qt6::Gui Qt6::Widgets)

if(MSVC)
  target_compile_options(akseq-qt PRIVATE /W4 /permissive- /utf-8)
else()
  target_compile_options(akseq-qt PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Qt's DLLs must be found at run time. The kit's bin directory is added to the test environment so a
# plain `ctest` or a manual launch works without a system-wide PATH change or a deploy step.
set_target_properties(akseq-qt PROPERTIES
  VS_DEBUGGER_ENVIRONMENT "PATH=${Qt6_DIR}/../../../bin;$ENV{PATH}")
