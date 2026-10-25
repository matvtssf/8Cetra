# THE SELF-UPDATER'S OWN SUITE (docs/146).
#
# Qt-free: everything in this directory links akseq_core and runs in a temporary folder with no window and no
# network. The in-place swap and its rollback are tested here, because that is the part of self-updating that
# must not be written on faith. The two CLI tests registered in the top-level CMakeLists drive the real
# application binary against LOCAL feeds, so the "is there a new version?" path is covered before the release
# repository exists.
set(AKSEQ_UPDATE_TEST_SOURCES update_tests.cpp)
set(AKSEQ_UPDATE_HAVE_ZIP_TESTS FALSE)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/zip_reader_tests.cpp")
  list(APPEND AKSEQ_UPDATE_TEST_SOURCES zip_reader_tests.cpp)
  set(AKSEQ_UPDATE_HAVE_ZIP_TESTS TRUE)
endif()

add_executable(akseq_update_tests ${AKSEQ_UPDATE_TEST_SOURCES})
target_link_libraries(akseq_update_tests PRIVATE akseq_core ${AKSEQ_ZLIB_TARGET})
if(AKSEQ_UPDATE_HAVE_ZIP_TESTS)
  target_compile_definitions(akseq_update_tests PRIVATE AKSEQ_UPDATE_HAVE_ZIP_TESTS=1)
endif()
if(MSVC)
  target_compile_options(akseq_update_tests PRIVATE /W4 /permissive- /utf-8)
else()
  target_compile_options(akseq_update_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME update_logic COMMAND akseq_update_tests)
# MEASURED at 91 s when another agent's build shared the machine; a timeout that tight turns machine load into a
# test failure. The test itself performs real folder swaps and archive work, so give it the same 300 s bound the
# long decoder tests use.
set_tests_properties(update_logic PROPERTIES TIMEOUT 300)
