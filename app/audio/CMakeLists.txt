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

if(WIN32)
  # WASAPI. The three libraries are the documented minimum for this backend:
  #   ole32 — CoInitializeEx / CoCreateInstance / CoTaskMemFree
  #   uuid  — the interface and device IIDs referenced by __uuidof()
  #   avrt  — AvSetMmThreadCharacteristicsW, the multimedia thread priority class
  set(AKSEQ_AUDIO_SOURCES wasapi_output.cpp)
  set(AKSEQ_AUDIO_LIBS ole32 uuid avrt winmm)
endif()

add_library(akseq_audio STATIC ${AKSEQ_AUDIO_SOURCES})

# The PUBLIC include root is the frozen interface (`akseq/audio/audio_output.h`), so any target that
# links `akseq_audio` can talk to the backend. The PRIVATE entry is this directory, which holds the
# parts that are deliberately not in the public tree: `audio_stats.h`, the ring buffer, and the
# per-platform sources. Making PRIVATE PUBLIC would put those on every consumer's include path.
get_filename_component(AKSEQ_AUDIO_INCLUDE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../core/include"
                       ABSOLUTE)

target_include_directories(akseq_audio
  PUBLIC  ${AKSEQ_AUDIO_INCLUDE_ROOT}
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
)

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

# `resampler.h` and `test_resampler.cpp` are present but NOT wired in and NOT passing yet (the
# continuity-across-chunks case and one off-by-one remain). They are deliberately not built or
# registered here: the gate suite must not carry a red test that means "work in progress" rather
# than "regression", and the app must keep linking. Register them in the same change that wires the
# resampler into the backend -- see the measured pitch defect noted in wasapi_output.cpp.
