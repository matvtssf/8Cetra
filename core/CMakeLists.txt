# The chip layer (SPU voices, ADPCM, envelope, mixing, pitch) is a real dependency of the core now:
# `src/play/player.cpp` drives it. The option therefore has to be declared before the source list,
# because without the chip layer the player cannot be built at all.
#
# It exists so a concurrently-edited chip layer can be excluded while someone works on the rest of
# the tree, or so a headless build can skip it. Excluding it drops the player too, and the chip
# tests with it.
option(AKSEQ_NO_CHIP "Build without the chip layer and the player that drives it" OFF)

set(AKSEQ_CORE_SOURCES
  src/base/sha256.cpp
  src/psf/psf_file.cpp
  src/codec/akao/akao_seq.cpp
  src/codec/akao/akao_encode.cpp
  src/emu/mips.cpp
  src/emu/machine.cpp
  src/view/piano_roll.cpp
  src/edit/song_edit.cpp
  src/edit/undo.cpp
)

if(NOT AKSEQ_NO_CHIP)
  list(APPEND AKSEQ_CORE_SOURCES src/play/player.cpp src/play/akao_bank.cpp)
endif()

add_library(akseq_core STATIC ${AKSEQ_CORE_SOURCES})

target_include_directories(akseq_core PUBLIC include)
target_compile_features(akseq_core PUBLIC cxx_std_20)
target_link_libraries(akseq_core PRIVATE ${AKSEQ_ZLIB_TARGET})

if(MSVC)
  target_compile_options(akseq_core PRIVATE /W4 /permissive-)
else()
  target_compile_options(akseq_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(NOT AKSEQ_NO_CHIP)
  add_subdirectory(src/chip)
  # The player is part of akseq_core and calls into the SPU engine, so the dependency is PUBLIC:
  # anything linking akseq_core and using the player needs akseq_chip's objects too.
  target_link_libraries(akseq_core PUBLIC akseq_chip)
endif()
