cmake_minimum_required(VERSION 3.20...3.31)

# THE VERSION HAS ONE SOURCE OF TRUTH: core/include/akseq/version.h.
#
# It used to be written twice -- once in `project()` here and once in the header -- and two copies of "0.7.2"
# is how the About dialog, the git tag and the update check start disagreeing about what build this is. The
# header is the copy the binary compiles, so CMake reads the numbers out of it; `tools/publish_release.ps1`
# parses the same header to name the tag and the assets. The stage name ("pre-preview") deliberately stays in
# the header only: CMake's project version has no place for it.
file(READ "${CMAKE_CURRENT_LIST_DIR}/core/include/akseq/version.h" AKSEQ_VERSION_HEADER)
foreach(_version_part Major Minor Patch)
  string(TOUPPER "${_version_part}" _version_part_upper)
  if(NOT AKSEQ_VERSION_HEADER MATCHES "k${_version_part} = ([0-9]+)")
    message(FATAL_ERROR
      "core/include/akseq/version.h: k${_version_part} is missing or not a plain number. "
      "The version is read from that header so the tag and the binary cannot drift apart.")
  endif()
  set(AKSEQ_VERSION_${_version_part_upper} "${CMAKE_MATCH_1}")
endforeach()

project(AkaoSequencer VERSION ${AKSEQ_VERSION_MAJOR}.${AKSEQ_VERSION_MINOR}.${AKSEQ_VERSION_PATCH} LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# ---------------------------------------------------------------------------
# THE SVG ASSETS, LISTED ONCE FOR BOTH CONSUMERS.
#
# The user assigned replacement SVGs to 8Cetra's drawn glyphs through `tools/icon_workbench` (the workbench
# stores one `<icon-id>.svg` per glyph there, with `currentColor` so the theme still tints it). "Any chance we
# can install them?" — installing means the app RENDERS those files instead of painting the glyph, so they are
# compiled into the binary as Qt resources (no asset path to lose at run time, no installer question).
#
# The list lives here, at the top level, because TWO targets must embed the same files: the shell
# (`ui/CMakeLists.txt`) and the MCP gate (`tests/CMakeLists.txt`), which compiles the real shell sources.
# `CONFIGURE_DEPENDS` means a new stored SVG is picked up by the next build without a hand-edited file list —
# the workbench's whole workflow is "paste an SVG, store it, rebuild", and a stale list would silently ignore
# the newest assignment.
#
# The background is embedded beside them: `ui/maestro.svg` is the user's requested default background, painted
# through the same Qt SVG renderer (see `ui/svg_icons.cpp`). Both lists are empty-safe: a checkout without the
# assets (or a kit without Qt6::Svg) simply keeps the painted glyphs.
set(AKSEQ_SVG_ICON_DIR "${CMAKE_SOURCE_DIR}/tools/icon_workbench/svg")
file(GLOB AKSEQ_SVG_ICON_FILES CONFIGURE_DEPENDS "${AKSEQ_SVG_ICON_DIR}/*.svg")
set(AKSEQ_SVG_BACKGROUND_FILES "${CMAKE_SOURCE_DIR}/ui/maestro.svg")
set(AKSEQ_BUNDLED_FONT_DIR "${CMAKE_SOURCE_DIR}/ui/fonts")
file(GLOB AKSEQ_BUNDLED_FONT_FILES CONFIGURE_DEPENDS "${AKSEQ_BUNDLED_FONT_DIR}/*.ttf")

# ---------------------------------------------------------------------------
# zlib: use the system copy if there is one, otherwise fetch a pinned release.
# Pinned so builds are reproducible and independent of the host's packages.
# ---------------------------------------------------------------------------
find_package(ZLIB QUIET)
if(ZLIB_FOUND)
  message(STATUS "akseq: zlib from system (${ZLIB_VERSION_STRING})")
  set(AKSEQ_ZLIB_TARGET ZLIB::ZLIB)
else()
  message(STATUS "akseq: zlib not found; fetching pinned v1.3.1")
  include(FetchContent)
  set(ZLIB_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(ZLIB_BUILD_TESTING OFF CACHE BOOL "" FORCE)
  set(ZLIB_INSTALL OFF CACHE BOOL "" FORCE)
  # AUDIT 04 B-07: zlib's own install rules bake ABSOLUTE paths ("${CMAKE_INSTALL_PREFIX}/lib") at configure
  # time, so they ignore `cmake --install --prefix` and try to write C:\Program Files. zlib is vendored and
  # must not install anything: this switch removes its install rules without touching ours.
  set(SKIP_INSTALL_ALL ON CACHE BOOL "zlib is vendored; do not install it" FORCE)
  FetchContent_Declare(zlib
    GIT_REPOSITORY https://github.com/madler/zlib.git
    GIT_TAG 51b7f2abdade71cd9bb0e7a373ef2610ec6f9daf
  )
  FetchContent_MakeAvailable(zlib)
  if(TARGET zlibstatic)
    set(AKSEQ_ZLIB_TARGET zlibstatic)
  elseif(TARGET zlib)
    set(AKSEQ_ZLIB_TARGET zlib)
  else()
    message(FATAL_ERROR "akseq: fetched zlib but found no usable target")
  endif()
  message(STATUS "akseq: zlib target = ${AKSEQ_ZLIB_TARGET}")
endif()

# ---------------------------------------------------------------------------
# zstd: RVZ GameCube disc images store their clusters zstd-compressed (docs/194). Licence: BSD-3-Clause,
# "Zstandard", Copyright (c) Meta Platforms, Inc. and affiliates. We use the BSD option; the full text is
# tracked at third_party/zstd/LICENSE and SHIPPED in the package's third-party folder, which is what the
# licence's binary-distribution clause asks for (the About dialog and README also credit it).
# Pinned to a release: a decoder change must never silently change which bytes a user's disc image yields.
# DECOMPRESSION ONLY: 8Cetra never writes zstd, so the compressor, CLI and tests are not built.
# ---------------------------------------------------------------------------
include(FetchContent)
set(ZSTD_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_CONTRIB OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_STATIC ON CACHE BOOL "" FORCE)
set(ZSTD_BUILD_COMPRESSION OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_DECOMPRESSION ON CACHE BOOL "" FORCE)
set(ZSTD_BUILD_DICTBUILDER OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_DEPRECATED OFF CACHE BOOL "" FORCE)
set(ZSTD_LEGACY_SUPPORT OFF CACHE BOOL "" FORCE)
FetchContent_Declare(zstd
  URL https://github.com/facebook/zstd/releases/download/v1.5.7/zstd-1.5.7.tar.gz
  URL_HASH SHA256=EB33E51F49A15E023950CD7825CA74A4A2B43DB8354825AC24FC1B7EE09E6FA3
  # The 1.5.7 release tarball has no root CMakeLists (that forwarding file is newer than the
  # release); its CMake project lives in build/cmake, the entry point the zstd README documents.
  SOURCE_SUBDIR build/cmake
)
FetchContent_MakeAvailable(zstd)
if(TARGET libzstd_static)
  set(AKSEQ_ZSTD_TARGET libzstd_static)
elseif(TARGET zstd::libzstd_static)
  set(AKSEQ_ZSTD_TARGET zstd::libzstd_static)
else()
  message(FATAL_ERROR "akseq: fetched zstd but found no usable static target")
endif()
message(STATUS "akseq: zstd target = ${AKSEQ_ZSTD_TARGET}")

# ---------------------------------------------------------------------------
# UnRAR: RSN (SNES SPC albums) and RAR archives use RAR4/RAR5 solid compression (docs / user request).
# Licence: UnRAR freeware licence by Alexander L. Roshal / RARLAB; full text is tracked at
# third_party/unrar/LICENSE and shipped in the package's third-party folder.
# UnRAR source code may be used in any software to handle RAR archives without limitations free of charge,
# but cannot be used to develop RAR (WinRAR) compatible archiver and to re-create RAR compression
# algorithm, which is proprietary.
# ---------------------------------------------------------------------------
FetchContent_Declare(unrar
  URL https://www.rarlab.com/rar/unrarsrc-7.3.3.tar.gz
  URL_HASH SHA256=D4221A218C58BE33154E0ABA4249B6F5EB022E9F72FA7BA3D61906F63BE8C970
)
FetchContent_MakeAvailable(unrar)

set(AKSEQ_UNRAR_SOURCES
  archive.cpp
  arcread.cpp
  blake2s.cpp
  cmddata.cpp
  consio.cpp
  crc.cpp
  crypt.cpp
  dll.cpp
  encname.cpp
  errhnd.cpp
  extinfo.cpp
  extract.cpp
  filcreat.cpp
  file.cpp
  filefn.cpp
  filestr.cpp
  find.cpp
  getbits.cpp
  global.cpp
  hash.cpp
  headers.cpp
  largepage.cpp
  list.cpp
  match.cpp
  options.cpp
  pathfn.cpp
  qopen.cpp
  rar.cpp
  rarvm.cpp
  rawread.cpp
  rdwrfn.cpp
  rijndael.cpp
  rs.cpp
  rs16.cpp
  scantree.cpp
  secpassword.cpp
  sha1.cpp
  sha256.cpp
  smallfn.cpp
  strfn.cpp
  strlist.cpp
  system.cpp
  threadpool.cpp
  timefn.cpp
  ui.cpp
  unicode.cpp
  unpack.cpp
  volume.cpp
)
if(WIN32)
  list(APPEND AKSEQ_UNRAR_SOURCES isnt.cpp motw.cpp)
endif()
list(TRANSFORM AKSEQ_UNRAR_SOURCES PREPEND "${unrar_SOURCE_DIR}/")

add_library(libunrar_static STATIC ${AKSEQ_UNRAR_SOURCES})
target_compile_definitions(libunrar_static PRIVATE RARDLL UNRAR SILENT)
if(NOT WIN32)
  find_package(Threads REQUIRED)
  target_compile_definitions(libunrar_static PRIVATE _FILE_OFFSET_BITS=64 _LARGEFILE_SOURCE RAR_SMP)
  target_link_libraries(libunrar_static PUBLIC Threads::Threads)
else()
  target_link_libraries(libunrar_static PUBLIC shlwapi powrprof psapi bcrypt ole32 oleaut32 wbemuuid)
endif()
target_include_directories(libunrar_static SYSTEM PUBLIC "${unrar_SOURCE_DIR}")
if(MSVC)
  target_compile_options(libunrar_static PRIVATE /w)
else()
  target_compile_options(libunrar_static PRIVATE -w)
endif()
set(AKSEQ_UNRAR_TARGET libunrar_static)
message(STATUS "akseq: unrar target = ${AKSEQ_UNRAR_TARGET}")

# AUDIT 04 B-09: CTEST provides the standard BUILD_TESTING switch. This was a bare `enable_testing()` with
# an unconditional test subdirectory, so every packaging build also compiled 90+ test executables. With
# `-DBUILD_TESTING=OFF` the product builds without them; the gate registrations at the bottom are inside the
# same guard.
include(CTest)

# ---------------------------------------------------------------------------
# THE FIXTURE DIRECTORY, RESOLVED BEFORE ANY SUBDIRECTORY IS ADDED.
#
# It has to be defined HERE, above `add_subdirectory(tests)`, because `tests/CMakeLists.txt` COMPILES
# the value into four test binaries as `AKSEQ_FIXTURE_DIR`, and a variable set after the subdirectory
# is added is simply not seen by it. It has to be ABSOLUTE for the same class of reason: the
# documented configure line below passes `-DAKSEQ_FIXTURE_DIR=FF7PSF`, and ctest runs each test with
# its WORKING DIRECTORY inside the build tree, where "FF7PSF" does not exist. Measured with the value
# left relative: `spu_loop_flags`, `mml_roundtrip`, `gate_g2_akao_roundtrip` and
# `gate_decoder_coverage` all reported SKIPPED instead of running, and a skip is not a pass
# (docs/04 4.5). One resolved value serves the compile-time definitions and the gate commands that
# take it as an argument, so neither depends on a working directory.
# ---------------------------------------------------------------------------
set(AKSEQ_FIXTURE_DIR "${CMAKE_SOURCE_DIR}/FF7PSF"
    CACHE PATH "Directory holding the user-supplied PSF fixtures")
if(NOT IS_ABSOLUTE "${AKSEQ_FIXTURE_DIR}")
  get_filename_component(AKSEQ_FIXTURE_DIR "${CMAKE_SOURCE_DIR}/${AKSEQ_FIXTURE_DIR}" ABSOLUTE)
endif()
# AUDIT 04 B-01: the default used to be `<src>/testdata`, which this repository neither contains nor tracks.
# A plain configure therefore compiled a nonexistent path into eight gate tests, every one returned 3, and
# ctest reported success having verified nothing. FF7PSF is the directory the README tells a user to fill,
# and every documented configure line already passed it explicitly. When it is genuinely absent (a fresh
# clone with no fixtures) say so at configure time instead of letting the gates go quiet.
if(NOT EXISTS "${AKSEQ_FIXTURE_DIR}")
  message(WARNING
    "akseq: fixture directory '${AKSEQ_FIXTURE_DIR}' does not exist. The PSF gates will report SKIPPED "
    "(a skip is never a pass). Put your PSF set in FF7PSF/ or pass -DAKSEQ_FIXTURE_DIR=<dir>.")
endif()

# THE QT SHELL'S SOURCES, DECLARED HERE RATHER THAN IN ui/CMakeLists.txt, because TWO targets need them and
# they live in two different subdirectories:
#
#   * `akseq-qt` — the product, in ui/ (plus its own main.cpp);
#   * `tests/gate_mcp_transport` — the in-process MCP gate, which drives the REAL MainWindow, because the MCP
#     seam reads that class's sequence, Playback and masks. A gate against a stub would test the transport and
#     nothing about the application, which is the failure docs/47 §2.4 exists to avoid.
#
# The list cannot live in `ui/CMakeLists.txt`: `add_subdirectory(tests)` runs BEFORE `add_subdirectory(ui)`
# below, so a variable set there does not exist yet when `tests/` is configured — MEASURED as
# "No SOURCES given to target: gate_mcp_transport", an add_executable with an empty list. Declared at the top
# level, both subdirectories see it, and ONE list means the gate cannot come to build a different shell than
# the one that ships.
set(AKSEQ_UI_SOURCES
  theme.h
  theme.cpp
  command_line.h
  command_line.cpp
  # External URLs go through the OS's default handler, with the Explorer handoff for an elevated build
  # (ui/external_link.h explains why the direct route fails there).
  external_link.h
  external_link.cpp
  cakewalk_zoom_widget.h
  cakewalk_zoom_widget.cpp
  icons.h
  icons.cpp
  # THE SVG ASSETS (the user's workbench assignments): the loader for the embedded icon SVGs and the default
  # background. CMake embeds the files as Qt resources; this target compiles the render side.
  svg_icons.h
  svg_icons.cpp
  shell.h
  shell.cpp
  # THE WII 2A03 CHANNEL-GROUP OPEN (Mega Man 9/10's _S1/_S2/_TR/_NO documents, 2026-12-06): the shell side of
  # the Song Info "Open Group" button, kept out of shell.cpp so the feature does not touch the shared file.
  wii_group_open.cpp
  playback.h
  playback.cpp
  arrangement_view.h
  arrangement_view.cpp
  effect_lanes_view.h
  effect_lanes_view.cpp
  effect_rack_view.h
  effect_rack_view.cpp
  # THE LFO FORM PICKER (2026-10-20): a button plus a small modal of the driver's own forms, rendered live,
  # with each form's index in the corner. One painter serves the button, the modal's cells and the check render.
  lfo_picker.h
  lfo_picker.cpp
  playhead_overlay.h
  playhead_overlay.cpp
  # THE METRONOME: the beat-to-sound rule in one header, shared by the transport bar and the self-test.
  metronome.h
  timeline_scale.h
  envelope_pane.h
  envelope_pane.cpp
  # THE COMPACT ADSR PREVIEW that stands beside the instrument tab's key-map strips (it is not the
  # EnvelopePane above: that pane is the full articulation editor and is no longer in the instrument tab).
  envelope_preview.h
  envelope_preview.cpp
  # THE TRACKER INSTRUMENT'S ENVELOPE EDITOR (docs/221): the Instruments tab's Volume/Pan/Pitch (and
  # cutoff-mode) node editor, for an instrument that came from an Impulse Tracker module.
  instrument_envelope_curve.h
  instrument_envelope_curve.cpp
  instrument_panel.h
  instrument_panel.cpp
  # THE INSTRUMENT-BANK / INDIVIDUAL EXPORT MODAL.
  instrument_export_dialog.h
  instrument_export_dialog.cpp
  # THE EFFECT DESTINATIONS MODAL. Moved out of the instrument pane's body at the user's request ("it's
  # making the instrument pane messy"); it is read-only capability information.
  instrument_destinations_dialog.h
  instrument_destinations_dialog.cpp
  value_spin.h
  value_spin.cpp
  io_dialogs.h
  io_dialogs.cpp
  # THE LOCAL LIBRARY CACHE QUESTION (the user, 2026-11-12): the ask a folder/ROM/one-song load makes
  # before the load's set/bank or driver engine is written into the local library, with the
  # fuller-cache warning when the load is one song of a bigger library.
  library_cache_prompt.h
  library_cache_prompt.cpp
  loading_progress.h
  loading_progress.cpp
  # THE MIDI IMPORT OPTIMIZATION MODAL (docs/153): what the file contains, the target's budget, the
  # wired policies and the presets. Frameless, theme-styled, catalogue-driven like every other modal.
  midi_import_dialog.h
  midi_import_dialog.cpp
  keyboard_pane.h
  keyboard_pane.cpp
  knob.h
  knob.cpp
  tracker_view.h
  tracker_view.cpp
  # THE SNAP PANE (the user, 2026-10-24): the header's snap toggle + level dropdown + triplet/dotted modifiers,
  # with `snap_grid.h` as the one model the pane that offers the levels and the three panes that snap share.
  snap_grid.h
  snap_pane.h
  snap_pane.cpp
  mml_view.h
  mml_view.cpp
  # THE HEX VIEWER (docs/89): the MML tab's second pane. A view of the loaded document and the explanation of
  # the byte under a click; the shell supplies the documents, core/hexdoc supplies their meaning.
  hex_view.h
  hex_view.cpp
  modulation_dialog.h
  modulation_dialog.cpp
  sample_view_pane.h
  sample_view_pane.cpp
  song_panel.h
  song_panel.cpp
  song_list_pane.h
  song_list_pane.cpp
  song_list_dialog.h
  song_list_dialog.cpp
  driver_change_dialog.h
  driver_change_dialog.cpp
  # THE DRIVER PICKERS' ONE LABEL AND ONE ORDER (the user, 2026-11-08): "<system> - <game>", in the
  # catalogue's release order. Header-only so a picker and a check compile the same rule.
  driver_picker.h
  # ONE TARGET SOUND LIBRARY PER OUTPUT DRIVER (the user's 2026-11-12 rule: the instrument mapping must work
  # for EVERY input driver to EVERY output driver, Impulse Tracker's output excepted). Header + Qt-free cpp,
  # shared by the shell and by the `target_library` test, so the mapping modal and its check cannot disagree
  # about what a target driver's library is.
  target_library.h
  target_library.cpp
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
  adaptation_dialog.h
  adaptation_dialog.cpp
  fm_to_sample_dialog.h
  fm_to_sample_dialog.cpp
  sample_to_fm_dialog.h
  sample_to_fm_dialog.cpp
  help_dialogs.h
  help_dialogs.cpp
  piano_roll_view.h
  piano_roll_view.cpp
  # THE SCORE (SHEET MUSIC) TAB (docs/149): the page painter, and the music-font glyph helper. The layout and
  # every musical/effect fact come from core (`view/score.h`, `view/score_effects.h`); this is the paint layer.
  score_view.h
  score_view.cpp
  score_glyphs.h
  score_glyphs.cpp
  # THE SELF-UPDATER'S UI HALF (docs/146): the release check's dialog, its download/progress page and the
  # "restart to install" hand-off. The install logic itself is Qt-free in core/update, because the swapper runs
  # before any QApplication exists.
  update_flow.h
  update_flow.cpp
  update_dialog.h
  update_dialog.cpp
  # THE IN-APP MCP SERVER (docs/47): the transport and the one seams header.
  mcp/akseq_debug_seams.h
  mcp/akseq_mcp.h
  mcp/akseq_mcp.cpp)
# These paths are relative to THIS file, and `tests/` is a different directory — so they are re-based for the
# test target below rather than silently resolving against the wrong directory.
set(AKSEQ_UI_SOURCES_ABS "")
foreach(_ui_source IN LISTS AKSEQ_UI_SOURCES)
  list(APPEND AKSEQ_UI_SOURCES_ABS "${CMAKE_SOURCE_DIR}/ui/${_ui_source}")
endforeach()

# ---------------------------------------------------------------------------
# THE QT RUNTIME GOES BESIDE THE EXECUTABLE, NOT ON THE CALLER'S PATH.
#
# THE DEFECT THIS FIXES, reported by the user 2026-10-16: launching `build-ui\ui\akseq-qt.exe` -- which is
# exactly the command docs/47 §2 gives for the in-app MCP server -- failed with
#   "Qt6Widgets.dll was not found", "Qt6Gui.dll was not found", "Qt6Core.dll was not found"
# because the build tree contained NO Qt DLLs at all (measured: 0 in `build-ui\ui`), so the exe started only
# when the caller happened to have `C:\Qt\<ver>\msvc2022_64\bin` on PATH. `tools/devshell.ps1` adds it, and
# `dist\8Cetra\` ships them, but a Python `subprocess`, a harness, or a double-click gets neither -- and a
# server that only starts from a developer's shell is not a server. `tools/package_dist.ps1` already deploys
# the runtime for the PACKAGE (its §"windeployqt" step, same flags, because the flags there were measured);
# this deploys it for the BUILD TREE so both paths are the same runtime and neither depends on PATH.
#
# `platforms\qwindows.dll` is the plugin that cannot be omitted: without it the app aborts with
# "This application failed to start because no Qt platform plugin could be initialized". windeployqt copies
# the plugin folders as well as the DLLs, which is why this is a deploy step rather than five file copies.
function(akseq_deploy_qt_runtime target)
  if(NOT WIN32)
    return()
  endif()
  if(NOT TARGET Qt6::windeployqt)
    # MEASURED: `Qt6::windeployqt` is an imported target from Qt6CoreTools, so it exists whenever Qt6's Core
    # component was found. A kit without it is reported rather than silently skipped, because the skip is the
    # defect this function exists to fix.
    message(STATUS "akseq: ${target}: Qt6::windeployqt is unavailable; the Qt runtime is NOT deployed beside it")
    return()
  endif()
  add_custom_command(TARGET ${target} POST_BUILD
    COMMAND Qt6::windeployqt $<IF:$<CONFIG:Debug>,--debug,--release> --no-compiler-runtime
            --no-system-d3d-compiler --no-opengl-sw --no-translations "$<TARGET_FILE:${target}>"
    COMMENT "deploying the Qt runtime beside $<TARGET_FILE_NAME:${target}>")
endfunction()

add_subdirectory(core)
add_subdirectory(tools)
# `tests` IS ADDED LAST, AFTER THE AUDIO BACKEND AND THE UI, AND THAT ORDER IS LOAD-BEARING.
#
# `tests/CMakeLists.txt` now builds `gate_mcp_transport`, which needs two things that exist only in later
# subdirectories: the shell's sources (`AKSEQ_UI_SOURCES`, set at the top of this file) and `akseq_audio`,
# which the Qt shell links `if(TARGET akseq_audio)`. Configured before them, the gate linked WITHOUT the audio
# backend and failed with one unresolved external (`akseq::audio::createAudioOutput`) — the same class of
# silent-divergence the audio-backend comment below records, caught this time by the linker rather than by a
# user hearing nothing. Every other test target is unaffected by the move, because none of them depends on a
# target defined later.

# THE WINDOWS SHELL IS RETIRED (docs/archive/17-qt-migration-plan.md phase Q7).
#
# The raw Win32/GDI shell now lives in legacy/win32-shell/ (audit UI-26). It is NO LONGER BUILT BY DEFAULT:
# the Qt 6 shell below is the application now. The source is kept so the port stays auditable and so a
# specific phase can be compared against what it replaced, but it is opt-in:
#
#     cmake -DAKSEQ_BUILD_WIN32_SHELL=ON
#
# Why opt-in rather than deleted: legacy/win32-shell/main.cpp is the reference for every behaviour ported
# in Q1-Q6, and deleting it would remove the only way to answer "did the port change what this did?". It is
# also ~10,000 lines that nothing in the objective asks to be destroyed. Keeping it outside app/ makes the
# product directory contain only the portable core, the audio backend and the Qt shell.
option(AKSEQ_BUILD_WIN32_SHELL "Also build the retired Win32/GDI shell in legacy/win32-shell/" OFF)
if(AKSEQ_BUILD_WIN32_SHELL AND WIN32 AND NOT AKSEQ_NO_CHIP)
  message(STATUS "akseq: building the RETIRED Win32 shell as well (AKSEQ_BUILD_WIN32_SHELL=ON)")
  add_subdirectory(legacy/win32-shell)
endif()

# THE AUDIO BACKEND, owned by the project rather than by a shell.
#
# It lives in app/audio/ but is added HERE, and that placement is load-bearing. While it was added from
# app/CMakeLists.txt, retiring the Win32 shell removed `akseq_audio` with it, and ui/CMakeLists.txt links
# it only `if(TARGET akseq_audio)` — so the Qt shell would have built clean and played nothing, with every
# check passing. Both shells now depend on it; neither owns it.
#
# `AKSEQ_NO_AUDIO` is the escape hatch (mirroring AKSEQ_NO_CHIP): without it a half-finished backend blocks
# the whole build, which is how gate runs were lost earlier in this project.
option(AKSEQ_NO_AUDIO "Build without the audio backend" OFF)
if(NOT AKSEQ_NO_AUDIO AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/app/audio/CMakeLists.txt")
  add_subdirectory(app/audio)
else()
  message(STATUS "akseq: no audio backend - the shell will run silent")
endif()

# The Qt 6 shell — THE APPLICATION. This is the target the project ships and run-cetra.cmd launches.
#
# ui/CMakeLists.txt skips itself when Qt6 is absent rather than failing, so a machine without a Qt kit
# still builds the core and the gates. That is a deliberate difference from a hard `find_package(... REQUIRED)`:
# the gates must stay runnable on a box that only wants to verify the core, which is what they are for.
if((WIN32 OR APPLE) AND NOT AKSEQ_NO_CHIP)
  add_subdirectory(ui)
endif()

# THE TEST SUITE, LAST: see the ordering note above `add_subdirectory(core)`. It needs the audio backend and
# the shell to exist, because `gate_mcp_transport` drives the real application. Guarded by BUILD_TESTING
# (audit 04 B-09); the acceptance-gate registrations at the bottom are inside the same guard.
if(BUILD_TESTING)
  add_subdirectory(tests)

  # THE SELF-UPDATER'S OWN SUITE (docs/146). The logic is Qt-free and tested in a temporary folder: the feed
  # parser, the version decision, the state file and the in-place swap/rollback all run there, with no network
  # and no GUI. The two CLI tests below drive the REAL application binary against LOCAL feeds, so the whole
  # "is there a new version?" path is covered before the release repository exists.
  add_subdirectory(tests/update)
  if(TARGET akseq-qt)
    add_test(NAME update_feed_cli
             COMMAND $<TARGET_FILE:akseq-qt> --check-updates
                     --update-source "${CMAKE_CURRENT_SOURCE_DIR}/tests/update/fixtures/newer.json")
    set_tests_properties(update_feed_cli PROPERTIES TIMEOUT 60)
    # A malformed feed must be a FAILURE, not a silent "up to date": --check-updates exits 2 (the documented
    # failure code), and WILL_FAIL is how ctest asserts that a non-zero code is the expected outcome.
    add_test(NAME update_feed_cli_bad
             COMMAND $<TARGET_FILE:akseq-qt> --check-updates
                     --update-source "${CMAKE_CURRENT_SOURCE_DIR}/tests/update/fixtures/malformed.json")
    set_tests_properties(update_feed_cli_bad PROPERTIES TIMEOUT 60 WILL_FAIL TRUE)
  endif()

# ---------------------------------------------------------------------------
# Acceptance gates (docs/04-verification-and-testing.md).
#
# Fixtures are user-supplied and never committed (dossier D9). The directory they live in is set near
# the top of this file, above `add_subdirectory(tests)`, because `tests/CMakeLists.txt` compiles it
# into four test binaries; see the comment there for why it is made absolute. When the fixtures are
# absent psfinfo exits 3, which CTest reports as SKIPPED. A skipped gate is never a passing gate.
# ---------------------------------------------------------------------------
add_test(NAME gate_g1_psf_container
         COMMAND psfinfo --verify "${AKSEQ_FIXTURE_DIR}")
set_tests_properties(gate_g1_psf_container PROPERTIES SKIP_RETURN_CODE 3)

# Gate M2: every track of every song must decode to a resolution — EVENT_END, or a return to an
# already-decoded address (which is what a song's infinite loop is). Anything else is a desync.
add_test(NAME gate_m2_akao_decode
         COMMAND psfinfo --decode "${AKSEQ_FIXTURE_DIR}")
set_tests_properties(gate_m2_akao_decode PROPERTIES SKIP_RETURN_CODE 3)

# Gate M2 goldens: a committed digest of each song's canonical event stream. The event streams
# themselves are a transcription of the music and are never committed (D9); the digest is 9 KB
# and is what makes a decoding regression visible and attributable to one song.
add_test(NAME gate_m2_golden_digest
         COMMAND psfinfo --digest "${AKSEQ_FIXTURE_DIR}"
                                  "${CMAKE_CURRENT_SOURCE_DIR}/tests/decode-digest.txt")
set_tests_properties(gate_m2_golden_digest PROPERTIES SKIP_RETURN_CODE 3)

# ---------------------------------------------------------------------------
# THE UI GATE (audit 04 T-15). Until this existed, the only ctest that linked the shell was
# gate_mcp_transport, and its checks are transport-level: clipped or overlapping widgets could coexist
# with a green suite (AGENTS.md section 7 records exactly that failure). This runs the application's own
# widget self-test headlessly, the same flag package_dist.ps1 already uses.
# ---------------------------------------------------------------------------
if(TARGET akseq-qt)
  add_test(NAME gate_ui COMMAND $<TARGET_FILE:akseq-qt> --selftest-ui --exit-after 20000)
  set_tests_properties(gate_ui PROPERTIES TIMEOUT 60)
  # THE HEX VIEWER'S CHECK (docs/89). It loads the FF7 PSF fixture and the FF5 .spc fixture through the shipping
  # load paths, then asserts the MML tab's hex pane end to end: the source list, every event byte's annotation,
  # the click explanation the pane reads back, the PSF/SPC/S-DSP field explanations, the playhead spans, and a
  # model edit rebuilding the document. SKIP_RETURN_CODE 3 is the same contract the core gates use: a machine
  # without the user-supplied fixtures reports SKIPPED, never a pass.
  add_test(NAME hex_view COMMAND $<TARGET_FILE:akseq-qt> --selftest-hex --exit-after 40000)
  set_tests_properties(hex_view PROPERTIES TIMEOUT 90 SKIP_RETURN_CODE 3)
endif()

# AUDIT 04 T-10: ctest's default timeout is 1500 s per test. The long decoders/renders get an explicit
# bound so a hang names itself in minutes, not half an hour. (Not every test yet -- the rest are short.)
foreach(long_test snes_library_scope playback_window gate_mcp_transport mml_roundtrip ff6_loops
                  ff5_walkable_export)
  if(TEST ${long_test})
    set_tests_properties(${long_test} PROPERTIES TIMEOUT 300)
  endif()
endforeach()

endif()  # BUILD_TESTING (audit 04 B-09): gates belong to the test suite.

# ---------------------------------------------------------------------------
# INSTALL RULES AND CPACK (audit 04 B-07).
#
# `cmake --install` used to do nothing: distribution depended entirely on tools/package_dist.ps1. These
# rules make the INSTALL part reproducible: the shell lands at the prefix root, the core library and headers
# under lib/ and include/. CPack can then zip that prefix.
#
# WHAT THESE RULES DELIBERATELY DO NOT DO YET: deploy the Qt runtime (windeployqt) and the MSVC runtime. That
# step still lives in package_dist.ps1, which remains the SHIPPING path; a CPack zip from this install tree is
# a development artefact until the runtime deploy is moved here too. Stated rather than implied, because an
# install tree that starts only on a developer machine is not a distribution.
# ---------------------------------------------------------------------------
if(TARGET akseq-qt)
  install(TARGETS akseq-qt RUNTIME DESTINATION . BUNDLE DESTINATION .)
endif()
install(TARGETS akseq_core ARCHIVE DESTINATION lib)
install(DIRECTORY core/include/akseq DESTINATION include)

set(CPACK_PACKAGE_NAME "8Cetra")
set(CPACK_PACKAGE_VENDOR "8Cetra")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "8Cetra development install tree (Qt runtime NOT deployed; use tools/package_dist.ps1 to ship)")
set(CPACK_GENERATOR "ZIP")
include(CPack)
