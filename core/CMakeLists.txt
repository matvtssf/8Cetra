add_library(akseq_core STATIC
  src/base/sha256.cpp
  src/psf/psf_file.cpp
  src/codec/akao/akao_seq.cpp
  src/emu/mips.cpp
  src/emu/machine.cpp
)

target_include_directories(akseq_core PUBLIC include)
target_compile_features(akseq_core PUBLIC cxx_std_20)
target_link_libraries(akseq_core PRIVATE ${AKSEQ_ZLIB_TARGET})

if(MSVC)
  target_compile_options(akseq_core PRIVATE /W4 /permissive-)
else()
  target_compile_options(akseq_core PRIVATE -Wall -Wextra -Wpedantic)
endif()
