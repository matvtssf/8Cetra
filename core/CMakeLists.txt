add_library(akseq_core STATIC
  src/base/sha256.cpp
  src/psf/psf_file.cpp
  src/codec/akao/akao_seq.cpp
  src/codec/akao/akao_encode.cpp
  src/emu/mips.cpp
  src/emu/machine.cpp
  src/view/piano_roll.cpp
)

target_include_directories(akseq_core PUBLIC include)
target_compile_features(akseq_core PUBLIC cxx_std_20)
target_link_libraries(akseq_core PRIVATE ${AKSEQ_ZLIB_TARGET})

if(MSVC)
  target_compile_options(akseq_core PRIVATE /W4 /permissive-)
else()
  target_compile_options(akseq_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

# The chip layer (SPU voices, ADPCM, envelope, mixing) has its own directory and its own
# CMakeLists, so a separate workstream can build on it without editing this shared file.
#
# Guarded by an option so a concurrent workstream's half-finished sources cannot block anyone
# else's build: `cmake -DAKSEQ_NO_CHIP=ON` configures the tree without the chip layer at all.
# This exists because a workstream that stops mid-edit otherwise makes the shared build fail for
# everybody, which in practice prevented the Lead from running the verification gates.
option(AKSEQ_NO_CHIP "Build without the chip layer (for working around another workstream's WIP)" OFF)
if(NOT AKSEQ_NO_CHIP)
  add_subdirectory(src/chip)
endif()
