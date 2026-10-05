# SPU / chip layer — owned by the chip workstream.
#
# This starts as an INTERFACE library so the whole tree still configures and builds before any
# chip sources exist. The owner turns it into a STATIC library with real sources:
#
#   add_library(akseq_chip STATIC spu_voice.cpp ...)
#   target_link_libraries(akseq_chip PUBLIC akseq_core)   # only if it needs core types
#
# Do not edit core/CMakeLists.txt: the Lead wires this directory in, and that file is shared
# with other concurrent workstreams.

add_library(akseq_chip INTERFACE)
target_include_directories(akseq_chip INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/../include)
target_compile_features(akseq_chip INTERFACE cxx_std_20)
