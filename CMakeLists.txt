cmake_minimum_required(VERSION 3.20)
project(AkaoSequencer VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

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
  FetchContent_Declare(zlib
    GIT_REPOSITORY https://github.com/madler/zlib.git
    GIT_TAG v1.3.1
    GIT_SHALLOW TRUE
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

enable_testing()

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
set(AKSEQ_FIXTURE_DIR "${CMAKE_SOURCE_DIR}/testdata"
    CACHE PATH "Directory holding the user-supplied PSF fixtures")
if(NOT IS_ABSOLUTE "${AKSEQ_FIXTURE_DIR}")
  get_filename_component(AKSEQ_FIXTURE_DIR "${CMAKE_SOURCE_DIR}/${AKSEQ_FIXTURE_DIR}" ABSOLUTE)
endif()

add_subdirectory(core)
add_subdirectory(tools)
add_subdirectory(tests)

# THE WINDOWS SHELL IS RETIRED (docs/17-qt-migration-plan.md phase Q7).
#
# `app/` is the raw Win32/GDI shell this migration replaces. It is NO LONGER BUILT BY DEFAULT: the Qt 6
# shell below is the application now. The source is kept so the port stays auditable and so a specific
# phase can be compared against what it replaced, but it is opt-in:
#
#     cmake -DAKSEQ_BUILD_WIN32_SHELL=ON
#
# Why opt-in rather than deleted: `app/main.cpp` is the reference for every behaviour ported in Q1-Q6, and
# deleting it would remove the only way to answer "did the port change what this did?". It is also
# ~10,000 lines that nothing in the objective asks to be destroyed.
option(AKSEQ_BUILD_WIN32_SHELL "Also build the retired Win32/GDI shell in app/" OFF)
if(AKSEQ_BUILD_WIN32_SHELL AND WIN32 AND NOT AKSEQ_NO_CHIP)
  message(STATUS "akseq: building the RETIRED Win32 shell as well (AKSEQ_BUILD_WIN32_SHELL=ON)")
  add_subdirectory(app)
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
if(WIN32 AND NOT AKSEQ_NO_CHIP)
  add_subdirectory(ui)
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
