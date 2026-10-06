add_executable(psfinfo psfinfo/main.cpp)
target_link_libraries(psfinfo PRIVATE akseq_core)


if(MSVC)
  target_compile_options(psfinfo PRIVATE /W4 /permissive-)
else()
  target_compile_options(psfinfo PRIVATE -Wall -Wextra -Wpedantic)
endif()
