# gate_signal_audit - run tools/signal_audit.py under ctest.
#
# WHAT IT CHECKS. `tools/signal_audit.py` parses every `ui/*.h` for names declared under `signals:` and
# asserts each name appears in a `connect(...)` somewhere in `ui/*.cpp`, with an allow-list for the
# genuinely internal signals that states WHY each is exempt. A signal that is declared, emitted, and
# never connected is a feature that looks finished and does nothing at all; no test of the view can see
# it, because a test of the view exercises the view (docs/29-unconnected-signals.md).
#
# IT IS GREEN ON ARRIVAL, AND THAT IS THE HONEST DESCRIPTION. [M] on 2026-10-12,
# `python tools\signal_audit.py` printed:
#
#     declared signals: 48
#     connected somewhere in ui/: 42
#     internal, with the reason: 3
#     === UNCONNECTED (3) ===
#       bodyWidthChanged / saveRequested / verticalZoomChanged
#     exit 0
#
# The tool has no `sys.exit()` at all, so it exits 0 whatever it finds: this gate CANNOT fail on an
# unconnected signal, and a green `gate_signal_audit` is NOT a claim that there are zero unconnected
# signals. docs/29 used to print a `=== UNCONNECTED (0) ===` sample and claim 4 internal exemptions;
# both numbers are stale, and the measured ones above are the truth. What this gate is worth is
# narrower but real: ctest now RE-RUNS the audit on every run, so the numbers land in
# `Testing/Temporary/LastTest.log` and a regression (a fourth unconnected signal) is visible in the
# test output even though the exit code does not move.
#
# WHY WIRE IT IN AT ALL. Because before this module the audit was a deliberate manual step - docs/29
# said so in as many words - and a source-level check that nobody runs is exactly how a
# declared-but-unconnected signal survives to a release.
#
# PASS = the tool exits 0. The interpreter is resolved at configure time and passed to the test
# explicitly, so on a machine with no Python this gate FAILS with a named reason rather than silently
# skipping: an audit that cannot run must not look green. `SKIP_RETURN_CODE 3` would have been
# permitted here, and is deliberately not used - 3 is this repository's "fixtures absent, run was
# skipped" code (docs/20 20.6), and "verification did not happen" reading as "nothing to verify" is the
# failure mode this round exists to remove.
#
# The file is both the module (`include(signal_audit.cmake)`) and the script ctest runs
# (`cmake -DAKSEQ_SIGNAL_AUDIT_RUN=1 ... -P tests/signal_audit.cmake`). The run branch is first and
# returns before any project-level command, which is what makes the dual use safe: `add_test` does not
# exist in `cmake -P` script mode.

# ---------------------------------------------------------------------------------------------------
# RUN MODE - invoked by the test command below, with -P. Everything it needs is passed explicitly,
# because `cmake -P` has no project and therefore no CMAKE_SOURCE_DIR of its own.
# ---------------------------------------------------------------------------------------------------
if(AKSEQ_SIGNAL_AUDIT_RUN)
  if(NOT AKSEQ_SIGNAL_AUDIT_ROOT)
    message(FATAL_ERROR "gate_signal_audit: AKSEQ_SIGNAL_AUDIT_ROOT was not passed")
  endif()

  # Degrade to a plain PATH search if configure time found nothing (or found a stale path).
  set(_py "${AKSEQ_SIGNAL_AUDIT_PYTHON}")
  if(NOT _py OR NOT EXISTS "${_py}")
    find_program(_py NAMES python python3 py)
  endif()
  if(NOT _py)
    message(FATAL_ERROR
      "gate_signal_audit: no Python interpreter found. Install Python, or configure with "
      "-DPython3_EXECUTABLE=<path> (or -DPYTHON_EXECUTABLE=<path>). Failing rather than skipping: an "
      "audit that cannot run must not report green.")
  endif()

  set(_script "${AKSEQ_SIGNAL_AUDIT_ROOT}/tools/signal_audit.py")
  if(NOT EXISTS "${_script}")
    message(FATAL_ERROR "gate_signal_audit: ${_script} is missing")
  endif()

  message(STATUS "gate_signal_audit: interpreter ${_py}")
  message(STATUS "gate_signal_audit: ${_script}")
  message(STATUS "gate_signal_audit: working directory ${AKSEQ_SIGNAL_AUDIT_ROOT}")

  execute_process(
    COMMAND "${_py}" "${_script}"
    WORKING_DIRECTORY "${AKSEQ_SIGNAL_AUDIT_ROOT}"
    RESULT_VARIABLE _rc
    OUTPUT_VARIABLE _out
    ERROR_VARIABLE _err)

  if(_out)
    message(STATUS "--- signal_audit.py stdout ---\n${_out}")
  endif()
  if(_err)
    message(STATUS "--- signal_audit.py stderr ---\n${_err}")
  endif()

  if(NOT _rc EQUAL 0)
    message(FATAL_ERROR
      "gate_signal_audit FAILED: tools/signal_audit.py exited ${_rc}. The audit output is above; "
      "docs/29-unconnected-signals.md records the signals that are known to be unconnected.")
  endif()

  message(STATUS "gate_signal_audit: signal_audit.py exited 0")
  return()
endif()

# ---------------------------------------------------------------------------------------------------
# MODULE MODE - included from tests/CMakeLists.txt.
# ---------------------------------------------------------------------------------------------------
find_package(Python3 COMPONENTS Interpreter QUIET)
set(AKSEQ_SIGNAL_AUDIT_PYTHON "")
if(Python3_Interpreter_FOUND)
  set(AKSEQ_SIGNAL_AUDIT_PYTHON "${Python3_EXECUTABLE}")
elseif(DEFINED Python_EXECUTABLE AND EXISTS "${Python_EXECUTABLE}")
  set(AKSEQ_SIGNAL_AUDIT_PYTHON "${Python_EXECUTABLE}")
elseif(DEFINED PYTHON_EXECUTABLE AND EXISTS "${PYTHON_EXECUTABLE}")
  set(AKSEQ_SIGNAL_AUDIT_PYTHON "${PYTHON_EXECUTABLE}")
else()
  # Last resort at configure time; the run branch repeats this search if the path is empty or stale.
  find_program(AKSEQ_SIGNAL_AUDIT_PYTHON NAMES python python3 py)
  if(NOT AKSEQ_SIGNAL_AUDIT_PYTHON)
    set(AKSEQ_SIGNAL_AUDIT_PYTHON "")
  endif()
endif()

add_test(NAME gate_signal_audit
         COMMAND "${CMAKE_COMMAND}"
                 "-DAKSEQ_SIGNAL_AUDIT_RUN=1"
                 "-DAKSEQ_SIGNAL_AUDIT_PYTHON=${AKSEQ_SIGNAL_AUDIT_PYTHON}"
                 "-DAKSEQ_SIGNAL_AUDIT_ROOT=${CMAKE_SOURCE_DIR}"
                 -P "${CMAKE_CURRENT_LIST_DIR}/signal_audit.cmake")
