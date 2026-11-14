# SPU / chip layer — owned by the chip workstream (milestone M6).
#
# This directory owns the whole chip layer: the library, its headers, and its tests. The tests are
# registered here rather than in tests/CMakeLists.txt because that file is shared with other
# concurrent workstreams, and because `add_test` works from a subdirectory (the root already calls
# enable_testing()).
#
# Every test in this directory is synthetic: synthetic ADPCM blocks, synthetic envelope registers,
# synthetic sound RAM. None of them needs a fixture, so none of them can silently skip. If a
# fixture-dependent test is ever added here it MUST exit 3 when fixtures are absent and be registered
# with SKIP_RETURN_CODE 3 (docs/04 §4.5, §4.10) — a skipped test is never a passing test.

add_library(akseq_chip STATIC
  spu_adpcm.cpp
  spu_adsr.cpp
  spu_voice.cpp
  psx_reverb.cpp
  # THE SNES S-DSP ECHO (docs/87 Section 4): the effect FF4/FF5/FF6 songs carry, played in place of the
  # PS1 reverb when `Sequence::snesEcho` is present. Header + source, arithmetic from the hardware docs.
  snes_echo.cpp
  # THE S-DSP'S 4-POINT GAUSSIAN RESAMPLER (docs/189 P3c-5): the chip's documented 512-entry coefficient table.
  snes_gaussian.cpp
  # THE S-DSP'S SHARED NOISE GENERATOR (docs/189 P3c-7): the documented 15-bit LFSR and its rate table.
  snes_dsp_noise.cpp
  # THE S-DSP ENVELOPE GENERATOR (docs/46 measured law, docs/189 P3c): attack/decay/sustain/release
  # in the chip's own 11-bit level and 32 kHz clock.
  snes_sdsp_envelope.cpp
  # THE NES APU (2A03) CORE (docs/189 P5 groundwork): pulse/triangle/noise + frame sequencer + the non-linear
  # mixer, so a native NES renderer has a deterministic generator to wrap.
  nes_apu.cpp
)

# Source layout does not mirror the include layout: headers are core/include/akseq/chip/ and sources
# are core/src/chip/. From here the include root is two levels up (core/include), not one — the
# INTERFACE-library placeholder this file started as used `../include`, which points at
# core/src/include and does not exist. It is resolved to an absolute path because MSVC does not
# normalise a `..` component inside an /I path (cl rejects `-I ...\src\chip\..\..\include`), and an
# absolute path also avoids depending on the build directory depth.
get_filename_component(AKSEQ_CHIP_INCLUDE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../include" ABSOLUTE)

target_include_directories(akseq_chip
  PUBLIC  ${AKSEQ_CHIP_INCLUDE_ROOT}
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
)
target_compile_features(akseq_chip PUBLIC cxx_std_20)

# The chip layer is pure DSP and currently depends on nothing: it is retargetable to another platform
# and usable without the rest of the core. It links akseq_core only if that ever changes.
# target_link_libraries(akseq_chip PUBLIC akseq_core)

if(MSVC)
  target_compile_options(akseq_chip PRIVATE /W4 /permissive-)
else()
  target_compile_options(akseq_chip PRIVATE -Wall -Wextra -Wpedantic)
endif()

set(AKSEQ_CHIP_TESTS
  test_spu_adpcm
  test_spu_adsr
  test_spu_pitch
  test_spu_mixer
  test_spu_determinism
  test_spu_quality
  test_sdsp_envelope
  test_sdsp_gaussian
  test_sdsp_noise
)

foreach(test_name IN LISTS AKSEQ_CHIP_TESTS)
  add_executable(${test_name} ${test_name}.cpp)
  target_link_libraries(${test_name} PRIVATE akseq_chip)
  if(MSVC)
    target_compile_options(${test_name} PRIVATE /W4 /permissive-)
  else()
    target_compile_options(${test_name} PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME ${test_name} COMMAND ${test_name})
endforeach()
