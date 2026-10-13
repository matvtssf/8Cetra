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

# THE SHELL'S SOURCES LIVE IN THE TOP-LEVEL CMakeLists.txt, because `tests/` is configured BEFORE this
# directory and the MCP gate there needs the same list. See the comment above `AKSEQ_UI_SOURCES` at the root.
if(NOT DEFINED AKSEQ_UI_SOURCES)
  message(FATAL_ERROR "akseq-ui: AKSEQ_UI_SOURCES is not defined; the root CMakeLists.txt must set it "
                      "before add_subdirectory(ui)")
endif()

add_executable(akseq-qt WIN32
  main.cpp
  ${AKSEQ_UI_SOURCES}
)

# THE IN-APP MCP SERVER (docs/47). Winsock + std::thread rather than QTcpServer, deliberately: a Qt network
# class would add a runtime DLL that `tools/package_dist.ps1` does not ship today, and a missing runtime DLL
# means the user's dist\8Cetra\8Cetra.exe will not start — the failure docs/25 exists for. `start()` is
# inert unless `--mcp-port N` (or AKSEQ_MCP_PORT) is given, so an ordinary run opens no socket and no thread.
if(WIN32)
  target_link_libraries(akseq-qt PRIVATE ws2_32)
endif()

# The project's own WASAPI backend, not a Qt audio class: docs/03 §3.8 keeps the audio thread out of
# the toolkit's hands. Linked only when the target exists, so a build without the audio backend still
# produces a working shell.
if(TARGET akseq_audio)
  target_link_libraries(akseq-qt PRIVATE akseq_audio)
  target_compile_definitions(akseq-qt PRIVATE AKSEQ_HAS_AUDIO=1)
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
