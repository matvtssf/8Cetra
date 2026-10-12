add_executable(psfinfo psfinfo/main.cpp)
target_link_libraries(psfinfo PRIVATE akseq_core)

# ff5tempo - the FF5 tempo census: the operand the decoder recovers per ROM song, whether it was
# RECOVERED or DEFAULTED, and the BPM/period the converter emits. Exists because the user reports
# FF5 tempo as inconsistent and the two candidate causes (a per-song fallback vs a uniform scale
# error) are told apart by exactly these columns.
add_executable(ff5tempo ff5tempo/main.cpp)
target_link_libraries(ff5tempo PRIVATE akseq_core)

# ff4import - a Super Famicom .spc snapshot plus a Final Fantasy VII .minipsf container in, a FF7 PSF
# playing FF4 music out. Kept separate from psfinfo because psfinfo only ever answers questions about a
# file that already exists, while this one produces a new artifact by combining two sources.
add_executable(ff4import ff4import/main.cpp)
target_link_libraries(ff4import PRIVATE akseq_core)


if(MSVC)
  target_compile_options(psfinfo PRIVATE /W4 /permissive-)
  target_compile_options(ff4import PRIVATE /W4 /permissive-)
  target_compile_options(ff5tempo PRIVATE /W4 /permissive-)
else()
  target_compile_options(psfinfo PRIVATE -Wall -Wextra -Wpedantic)
  target_compile_options(ff4import PRIVATE -Wall -Wextra -Wpedantic)
  target_compile_options(ff5tempo PRIVATE -Wall -Wextra -Wpedantic)
endif()
