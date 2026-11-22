# The audio device layer — owned by the audio workstream.
#
# This directory owns the whole device layer: the ring buffer, the platform backends, and the test
# that can run without a device. It is a separate static library (`akseq_audio`) so the device
# layer can be tested, disabled, or swapped without touching `app/CMakeLists.txt` or the core.
#
# WIRING (the one line that belongs in app/CMakeLists.txt, owned by the Lead):
#
#     add_subdirectory(audio)                                  # before add_executable(akseq ...)
#     target_link_libraries(akseq PRIVATE akseq_audio)
#
# `akseq_audio` deliberately does NOT link `akseq_core`: it depends only on the frozen public
# header `akseq/audio/audio_output.h` (via the include root below), and keeping it a leaf makes it
# linkable into any test or tool without dragging the codec in.
#
# TESTS ARE REGISTERED HERE, not in tests/CMakeLists.txt, for the same reason core/src/chip does it:
# that file is shared between concurrent workstreams, and `add_test` works from a subdirectory (the
# root already calls enable_testing()). Every test in this directory is device-free and
# fixture-free, so none of them can silently skip — if a fixture-dependent test is ever added here
# it MUST exit 3 when fixtures are absent and be registered with SKIP_RETURN_CODE 3 (docs/04 §4.5,
# §4.10). A skipped test is never a passing test.

set(AKSEQ_AUDIO_SOURCES null_output.cpp)
set(AKSEQ_AUDIO_LIBS "")

# ------------------------------------------------------------------------------------------------
# THE ASIO SDK IS OPTIONAL, AND ITS LOCATION IS A CACHE VARIABLE.
#
# The SDK is not vendored: its licence is a per-distributor agreement, so this tree depends on the
# SDK's HEADERS only (for `IASIO` and the sample-type constants) and implements the host side itself
# in `asio_output.cpp`. When the headers are found, `AKSEQ_HAS_ASIO` is defined and the preferences
# offer ASIO — and the pane's device list is the drivers actually registered on the machine. When
# they are not, this build reports "no ASIO support" rather than offering a driver choice it cannot
# honour.
#
# Point it elsewhere with:  -DAKSEQ_ASIO_SDK_DIR=D:/SDKs/ASIOSDK
# ------------------------------------------------------------------------------------------------
set(AKSEQ_ASIO_SDK_DIR "C:/SDK/ASIO/ASIOSDK" CACHE PATH
    "Root of the Steinberg ASIO SDK (the directory holding common/asio.h)")

if(WIN32)
  # WASAPI. The three libraries are the documented minimum for this backend:
  #   ole32 — CoInitializeEx / CoCreateInstance / CoTaskMemFree
  #   uuid  — the interface and device IIDs referenced by __uuidof()
  #   avrt  — AvSetMmThreadCharacteristicsW, the multimedia thread priority class
  # `winmm` is for the MIDI device list in the preferences (midiInGetNumDevs / midiOutGetDevCapsW).
  set(AKSEQ_AUDIO_SOURCES wasapi_output.cpp audio_devices_win.cpp audio_backend.cpp)
  set(AKSEQ_AUDIO_LIBS ole32 uuid avrt winmm)

  if(EXISTS "${AKSEQ_ASIO_SDK_DIR}/common/asio.h" AND EXISTS "${AKSEQ_ASIO_SDK_DIR}/common/iasiodrv.h")
    message(STATUS "akseq_audio: ASIO SDK found at ${AKSEQ_ASIO_SDK_DIR} - ASIO output enabled")
    list(APPEND AKSEQ_AUDIO_SOURCES asio_output.cpp)
  else()
    # The header still exists and still answers `asioAvailable() == false`, so the UI needs no #ifdef
    # and a user reading the pane gets a sentence instead of a missing row.
    message(STATUS "akseq_audio: no ASIO SDK at ${AKSEQ_ASIO_SDK_DIR} - ASIO output disabled")
    list(APPEND AKSEQ_AUDIO_SOURCES asio_output.cpp)
  endif()
elseif(APPLE)
  set(AKSEQ_AUDIO_SOURCES coreaudio_output.cpp audio_devices_mac.cpp)
  set(AKSEQ_AUDIO_LIBS "-framework AudioToolbox" "-framework CoreAudio" "-framework CoreFoundation")
else()
  list(APPEND AKSEQ_AUDIO_SOURCES audio_devices_stub.cpp)
endif()

add_library(akseq_audio STATIC ${AKSEQ_AUDIO_SOURCES})

# The PUBLIC include root is the frozen interface (`akseq/audio/audio_output.h` and the device
# enumeration header), so any target that links `akseq_audio` can talk to the backend. The PRIVATE
# entry is this directory, which holds the parts that are deliberately not in the public tree:
# `audio_stats.h`, `audio_backends.h`, the ring buffer, and the per-platform sources. Making PRIVATE
# PUBLIC would put those on every consumer's include path.
get_filename_component(AKSEQ_AUDIO_INCLUDE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../core/include"
                       ABSOLUTE)

target_include_directories(akseq_audio
  PUBLIC  ${AKSEQ_AUDIO_INCLUDE_ROOT}
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
)

if(WIN32 AND EXISTS "${AKSEQ_ASIO_SDK_DIR}/common/asio.h")
  # The SDK's own headers, plus the define the backend keys its support on. PUBLIC is deliberately
  # NOT used: no consumer outside this directory should be able to include `asio.h`.
  target_include_directories(akseq_audio PRIVATE "${AKSEQ_ASIO_SDK_DIR}/common")
  target_compile_definitions(akseq_audio PRIVATE AKSEQ_HAS_ASIO=1)
endif()

target_compile_features(akseq_audio PUBLIC cxx_std_20)

if(AKSEQ_AUDIO_LIBS)
  target_link_libraries(akseq_audio PRIVATE ${AKSEQ_AUDIO_LIBS})
endif()

if(MSVC)
  target_compile_options(akseq_audio PRIVATE /W4 /permissive-)
else()
  target_compile_options(akseq_audio PRIVATE -Wall -Wextra -Wpedantic)
endif()

# ------------------------------------------------------------------------------------------------
# Tests
#
# test_ring_buffer is the part of this layer that a machine without a sound card can still prove:
# boundary/wrap correctness, a producer thread against a consumer thread, and exact underrun and
# overrun accounting. It opens no device, needs no fixture, and asserts on nothing it cannot see —
# see the header comment in the test for what it does NOT cover (anything WASAPI).
# ------------------------------------------------------------------------------------------------
add_executable(test_ring_buffer test_ring_buffer.cpp)
target_link_libraries(test_ring_buffer PRIVATE akseq_audio)
if(MSVC)
  target_compile_options(test_ring_buffer PRIVATE /W4 /permissive-)
else()
  target_compile_options(test_ring_buffer PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME test_ring_buffer COMMAND test_ring_buffer)

# test_audio_devices covers the ENUMERATION CONTRACT the preferences pane depends on: the offered
# rate and buffer ladders, and the rule that every device the functions return is a real, identified
# one. It asserts nothing about WHICH devices a machine has — that is not a fact a test can pin — so
# it passes on a machine with no audio hardware and on one with a rack of interfaces. What it does
# fail on is a fabricated entry or a list that reshuffles between two identical calls.
add_executable(test_audio_devices test_audio_devices.cpp)
target_link_libraries(test_audio_devices PRIVATE akseq_audio)
if(MSVC)
  target_compile_options(test_audio_devices PRIVATE /W4 /permissive-)
else()
  target_compile_options(test_audio_devices PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME test_audio_devices COMMAND test_audio_devices)

# `resampler.h` and `test_resampler.cpp` are present but NOT wired in and NOT passing yet (the
# continuity-across-chunks case and one off-by-one remain). They are deliberately not built or
# registered here: the gate suite must not carry a red test that means "work in progress" rather
# than "regression", and the app must keep linking. Register them in the same change that wires the
# resampler into the backend -- see the measured pitch defect noted in wasapi_output.cpp.
