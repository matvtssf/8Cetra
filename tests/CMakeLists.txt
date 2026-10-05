add_executable(psf_robustness psf_robustness.cpp)
target_link_libraries(psf_robustness PRIVATE akseq_core)

if(MSVC)
  target_compile_options(psf_robustness PRIVATE /W4 /permissive-)
else()
  target_compile_options(psf_robustness PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Needs no fixtures, so this gate runs everywhere.
add_test(NAME robustness_psf_container COMMAND psf_robustness)
