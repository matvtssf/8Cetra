# The Qt 6 desktop shell (docs/16-qt-migration-plan.md).
#
# This target is ADDITIVE. The Win32 shell in app/ keeps building until the Qt shell reaches parity
# (phase Q7), so the project is never without a working UI. Nothing in core/ changes for this.

find_package(Qt6 QUIET COMPONENTS Core Gui Widgets Svg PrintSupport)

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

set(AKSEQ_WIN32_RESOURCES "")
if(WIN32)
  set(AKSEQ_WIN32_RESOURCES "${CMAKE_CURRENT_SOURCE_DIR}/8Cetra.rc")
endif()

add_executable(akseq-qt WIN32
  main.cpp
  ${AKSEQ_UI_SOURCES}
  ${AKSEQ_WIN32_RESOURCES}
)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/8Cetra.ico")
  qt6_add_resources(akseq-qt "akseq_app_icon"
    PREFIX "/app"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES "${CMAKE_CURRENT_SOURCE_DIR}/8Cetra.ico" "${CMAKE_CURRENT_SOURCE_DIR}/8Cetra.svg")
endif()

# BUNDLED OPEN-SOURCE FONTS (SIL OFL 1.1: Inter, JetBrains Mono, Noto Music).
# Embedded as Qt resources under `/fonts` so UI text, monospace grids (Tracker, Hex, MML) and Score
# notation symbols render identically across Windows, macOS and Linux with no system-font dependency.
file(GLOB AKSEQ_BUNDLED_FONT_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/fonts/*.ttf")
if(AKSEQ_BUNDLED_FONT_FILES)
  qt6_add_resources(akseq-qt "akseq_bundled_fonts"
    PREFIX "/fonts"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/fonts"
    FILES ${AKSEQ_BUNDLED_FONT_FILES})
endif()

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

# THE SVG ICON ASSETS (the user's workbench assignments) AND THE DEFAULT BACKGROUND.
#
# Qt6::Svg is the renderer `ui/svg_icons.cpp` uses; the kit has it, but a kit without it must still configure —
# so the compile definition is what the source tests, and without it every icon keeps its painted form. The
# resources are embedded from the top-level lists so the shell and the MCP gate embed exactly the same bytes;
# `qt6_add_resources` keeps the resource alias equal to the file name (`:/icons/<icon-id>.svg`), which is the
# lookup key `svg_icons.cpp` derives from the icon id.
if(TARGET Qt6::Svg)
  target_link_libraries(akseq-qt PRIVATE Qt6::Svg)
  target_compile_definitions(akseq-qt PRIVATE AKSEQ_HAS_QT_SVG=1)
  if(AKSEQ_SVG_ICON_FILES)
    qt6_add_resources(akseq-qt "akseq_svg_icons"
      PREFIX "/icons"
      BASE "${AKSEQ_SVG_ICON_DIR}"
      FILES ${AKSEQ_SVG_ICON_FILES})
  endif()
  if(EXISTS "${AKSEQ_SVG_BACKGROUND_FILES}")
    qt6_add_resources(akseq-qt "akseq_svg_background"
      PREFIX "/background"
      BASE "${CMAKE_SOURCE_DIR}/ui"
      FILES ${AKSEQ_SVG_BACKGROUND_FILES})
  endif()
else()
  message(STATUS "akseq-ui: Qt6::Svg not found; icons keep their painted forms and the SVG background is off")
endif()

# THE SCORE VIEW'S PRINT BUTTON (the user, 2026-10-28). Qt6::PrintSupport is what turns the score's sheets
# into printer output; the kit has it, but a kit without it must still configure and run, so the compile
# definition is what the source tests — without it the button exists and says printing is unavailable in
# this build instead of failing to link.
if(TARGET Qt6::PrintSupport)
  target_link_libraries(akseq-qt PRIVATE Qt6::PrintSupport)
  target_compile_definitions(akseq-qt PRIVATE AKSEQ_HAS_PRINT_SUPPORT=1)
else()
  message(STATUS "akseq-ui: Qt6::PrintSupport not found; the score view's print button is disabled")
endif()

# THE FIXTURE DIRECTORIES, for `--selftest-hex` (docs/89). They are the SAME user-supplied directories the core
# gates compile in (never committed): FF7PSF for the PSF half and FF5SNES for the .spc half. Compiled in rather
# than passed on the command line so the check names one fixture and cannot quietly run against another; a
# missing directory makes the check report SKIPPED (exit 3), exactly like the gates.
target_compile_definitions(akseq-qt PRIVATE
  "AKSEQ_FIXTURE_DIR=\"${AKSEQ_FIXTURE_DIR}\""
  "AKSEQ_SPC_FIXTURE_DIR=\"${CMAKE_SOURCE_DIR}/FF5SNES\"")

if(MSVC)
  # AUDIT 04 B-06: /WX makes AGENTS.md section 7's "zero warnings in ui/" a build rule instead of a promise.
  # The clean build is warning-free today; a new warning now fails the build at the point it is introduced.
  # /bigobj: shell.cpp crossed the ~32k-section object limit as the N64 families' Song Info and route code
  # landed (C1128, 2026-11-28).
  target_compile_options(akseq-qt PRIVATE /W4 /permissive- /utf-8 /WX /bigobj /guard:cf)
  # Match Linux/macOS 8 MiB default main-thread stack reserve on Windows (default is 1 MiB) so deep Qt
  # dialog/preview/codec call chains cannot overflow the guard page.
  target_link_options(akseq-qt PRIVATE /STACK:8388608 /guard:cf /CETCOMPAT)
else()
  target_compile_options(akseq-qt PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Qt's DLLs must be found at run time. `VS_DEBUGGER_ENVIRONMENT` covers a launch from inside Visual Studio
# ONLY; it does nothing for a `ctest` run, a PowerShell launch, or the Python `subprocess` that talks to the
# in-app MCP server -- and MEASURED 2026-10-16 the build tree held ZERO Qt DLLs, so every one of those
# launches died with "Qt6Widgets.dll was not found". The comment that used to sit here claimed a manual
# launch worked "without a deploy step"; it did not, and the user hit exactly that. The real fix is the
# deploy below.
set_target_properties(akseq-qt PROPERTIES
  VS_DEBUGGER_ENVIRONMENT "PATH=${Qt6_DIR}/../../../bin;$ENV{PATH}")
if(APPLE)
  set_target_properties(akseq-qt PROPERTIES
    OUTPUT_NAME "8Cetra"
    MACOSX_BUNDLE TRUE
    MACOSX_BUNDLE_BUNDLE_NAME "8Cetra"
    # THE BUNDLE MUST REPORT THE SAME VERSION AS THE BINARY (0.8.13): without these two properties the
    # generated Info.plist carries empty CFBundleVersion/CFBundleShortVersionString, so Finder's Get Info
    # disagrees with Help > About even when the executable is correct.
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}")
endif()

# THE QT RUNTIME BESIDE THE EXE. See the long note above `akseq_deploy_qt_runtime` in the root CMakeLists:
# without this the build-tree exe -- which is the one docs/47's MCP command line names -- only starts from a
# shell that already has the Qt bin directory on PATH.
akseq_deploy_qt_runtime(akseq-qt)

if(WIN32)
  # Clear any inherited Low Mandatory Integrity Label (e.g. from a sandboxed workspace folder) so Windows
  # does not force akseq-qt.exe to launch at Low Integrity Level and block saving outside the repo.
  add_custom_command(TARGET akseq-qt POST_BUILD
    COMMAND ${CMAKE_COMMAND} "-DEXE=$<TARGET_FILE:akseq-qt>"
            -P "${CMAKE_SOURCE_DIR}/tools/set_medium_integrity.cmake"
    COMMENT "Ensuring Medium integrity level on akseq-qt.exe")
endif()
