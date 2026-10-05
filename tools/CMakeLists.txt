add_executable(psfinfo psfinfo/main.cpp)
target_link_libraries(psfinfo PRIVATE akseq_core)

# Catalog generator. Reads locales/en.txt and locales/ja.txt and emits the C++ table. It depends on
# nothing but the standard library on purpose, and it refuses to emit anything when the two catalogs
# disagree about their key set - a missing Japanese string must stop the build rather than fall back
# to English silently (docs/07 L-1).
add_executable(locgen locgen/main.cpp)

if(MSVC)
  target_compile_options(psfinfo PRIVATE /W4 /permissive-)
  target_compile_options(locgen PRIVATE /W4 /permissive-)
else()
  target_compile_options(psfinfo PRIVATE -Wall -Wextra -Wpedantic)
  target_compile_options(locgen PRIVATE -Wall -Wextra -Wpedantic)
endif()
