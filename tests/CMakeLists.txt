add_executable(psf_robustness psf_robustness.cpp)
target_link_libraries(psf_robustness PRIVATE akseq_core)

add_executable(unit_checks unit_checks.cpp)
target_link_libraries(unit_checks PRIVATE akseq_core)

foreach(tgt psf_robustness unit_checks)
  if(MSVC)
    target_compile_options(${tgt} PRIVATE /W4 /permissive-)
  else()
    target_compile_options(${tgt} PRIVATE -Wall -Wextra -Wpedantic)
  endif()
endforeach()

# Neither gate needs fixtures, so they run everywhere.
add_test(NAME robustness_psf_container COMMAND psf_robustness)
add_test(NAME unit_known_answers COMMAND unit_checks)
