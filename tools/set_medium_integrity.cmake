# Clears any inherited Low Mandatory Integrity Label (e.g. from a sandboxed workspace folder)
# on a Windows executable so CreateProcess does not launch it at Low Integrity Level and block
# saving files outside the repository.
if(WIN32 AND DEFINED EXE AND EXISTS "${EXE}")
  execute_process(
    COMMAND icacls "${EXE}" /setintegritylevel M
    RESULT_VARIABLE _rc
    OUTPUT_QUIET
    ERROR_QUIET)
  if(NOT _rc EQUAL 0)
    message(STATUS "set_medium_integrity: icacls returned ${_rc} for ${EXE} (continuing)")
  endif()
endif()
