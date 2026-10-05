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

add_subdirectory(core)
add_subdirectory(tools)
add_subdirectory(tests)

# The desktop application. Guarded so a headless or non-Windows build of the core and the gates
# does not need a GUI toolchain: `cmake -DAKSEQ_NO_APP=ON`.
#
# Also excluded under AKSEQ_NO_CHIP: the app IS a player, so without the player there is nothing for
# it to drive. Skipping the target says that plainly, where building it and failing to link would
# have blamed the linker for a configuration choice.
option(AKSEQ_NO_APP "Build without the desktop application" OFF)
if(AKSEQ_NO_CHIP AND NOT AKSEQ_NO_APP)
  message(STATUS "akseq: app skipped - it needs the player, which AKSEQ_NO_CHIP removes")
endif()
if(NOT AKSEQ_NO_APP AND WIN32 AND NOT AKSEQ_NO_CHIP)
  add_subdirectory(app)
endif()

# ---------------------------------------------------------------------------
# Acceptance gates (docs/04-verification-and-testing.md).
#
# Fixtures are user-supplied and never committed (dossier D9), so this gate
# needs a path to them:
#     cmake -S . -B build -DAKSEQ_FIXTURE_DIR=FF7PSF
# When the fixtures are absent psfinfo exits 3, which CTest reports as SKIPPED.
# A skipped gate is never a passing gate.
# ---------------------------------------------------------------------------
set(AKSEQ_FIXTURE_DIR "${CMAKE_SOURCE_DIR}/testdata"
    CACHE PATH "Directory holding the user-supplied PSF fixtures")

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
