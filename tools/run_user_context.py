"""Run a command in the user's interactive desktop session (WinSta0\\Default) and wait for it.

Antigravity's agent shell runs in a sandbox session with no interactive desktop. Qt programs (akseq-qt.exe, the
gate_* tests) die there with 0xC0000142 (STATUS_DLL_INIT_FAILED) - that is the session, not the code.
This launches the child with lpDesktop = WinSta0\\Default and CREATE_NEW_CONSOLE, as AGENTS.md section 17 requires,
redirecting stdout/stderr to a log file the agent can read.

usage: python tools/run_user_context.py <log-file> <exe> [args...]
exit code: the child's exit code (or 124 on the 600 s timeout).
"""
import ctypes
import os
import subprocess
import sys
import time
from ctypes import wintypes

CREATE_NEW_CONSOLE = 0x00000010


def main() -> int:
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    log = os.path.abspath(sys.argv[1])
    cmd = subprocess.list2cmdline(sys.argv[2:])
    # The log is written by cmd.exe so the child needs no handle inheritance across the desktop boundary.
    full = 'cmd.exe /c "%s > "%s" 2>&1"' % (cmd, log)

    class STARTUPINFO(ctypes.Structure):
        _fields_ = [("cb", wintypes.DWORD), ("lpReserved", wintypes.LPWSTR), ("lpDesktop", wintypes.LPWSTR),
                    ("lpTitle", wintypes.LPWSTR), ("dwX", wintypes.DWORD), ("dwY", wintypes.DWORD),
                    ("dwXSize", wintypes.DWORD), ("dwYSize", wintypes.DWORD), ("dwXCountChars", wintypes.DWORD),
                    ("dwYCountChars", wintypes.DWORD), ("dwFillAttribute", wintypes.DWORD),
                    ("dwFlags", wintypes.DWORD), ("wShowWindow", wintypes.WORD), ("cbReserved2", wintypes.WORD),
                    ("lpReserved2", ctypes.c_void_p), ("hStdInput", wintypes.HANDLE),
                    ("hStdOutput", wintypes.HANDLE), ("hStdError", wintypes.HANDLE)]

    class PROCESS_INFORMATION(ctypes.Structure):
        _fields_ = [("hProcess", wintypes.HANDLE), ("hThread", wintypes.HANDLE), ("dwProcessId", wintypes.DWORD),
                    ("dwThreadId", wintypes.DWORD)]

    si = STARTUPINFO()
    si.cb = ctypes.sizeof(si)
    si.lpDesktop = "WinSta0\\Default"
    pi = PROCESS_INFORMATION()
    k32 = ctypes.windll.kernel32
    k32.CreateProcessW.argtypes = [wintypes.LPCWSTR, wintypes.LPWSTR, ctypes.c_void_p, ctypes.c_void_p,
                                   wintypes.BOOL, wintypes.DWORD, ctypes.c_void_p, wintypes.LPCWSTR,
                                   ctypes.POINTER(STARTUPINFO), ctypes.POINTER(PROCESS_INFORMATION)]
    ok = k32.CreateProcessW(None, ctypes.create_unicode_buffer(full), None, None, False, CREATE_NEW_CONSOLE,
                            None, os.getcwd(), ctypes.byref(si), ctypes.byref(pi))
    if not ok:
        print("CreateProcessW failed: %d" % ctypes.GetLastError())
        return 3
    deadline = time.time() + 600
    while time.time() < deadline:
        if k32.WaitForSingleObject(pi.hProcess, 500) == 0:
            code = wintypes.DWORD()
            k32.GetExitCodeProcess(pi.hProcess, ctypes.byref(code))
            return int(code.value)
    return 124


if __name__ == "__main__":
    sys.exit(main())
