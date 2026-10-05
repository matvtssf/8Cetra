# The desktop application.
#
# This is the only platform-specific directory in the tree. Everything it draws comes from
# akseq_core, which stays portable, so replacing this shell later is a contained job.

add_executable(akseq WIN32 main.cpp)

target_link_libraries(akseq PRIVATE akseq_core user32 gdi32)

if(MSVC)
  target_compile_options(akseq PRIVATE /W4 /permissive-)
else()
  target_compile_options(akseq PRIVATE -Wall -Wextra -Wpedantic)
endif()
