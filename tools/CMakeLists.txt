add_executable(psfinfo psfinfo/main.cpp)
target_link_libraries(psfinfo PRIVATE akseq_core)

# ff4import - a Super Famicom .spc snapshot plus a Final Fantasy VII .minipsf container in, a FF7 PSF
# playing FF4 music out. Kept separate from psfinfo because psfinfo only ever answers questions about a
# file that already exists, while this one produces a new artifact by combining two sources.
add_executable(ff4import ff4import/main.cpp)
target_link_libraries(ff4import PRIVATE akseq_core)


if(MSVC)
  target_compile_options(psfinfo PRIVATE /W4 /permissive-)
  target_compile_options(ff4import PRIVATE /W4 /permissive-)
else()
  target_compile_options(psfinfo PRIVATE -Wall -Wextra -Wpedantic)
  target_compile_options(ff4import PRIVATE -Wall -Wextra -Wpedantic)
endif()
