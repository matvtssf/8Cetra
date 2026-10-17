"""Close a child application politely on Windows (audit 04 S-14).

`subprocess.Popen.terminate()` is `TerminateProcess` on Windows: no WM_CLOSE, no settings write, no
`aboutToQuit` teardown. The MCP probes claimed their close was polite when it was not, which can mask a
graceful-shutdown defect. This helper posts WM_CLOSE to every top-level window the process owns, waits for it
to exit, and reports whether it did; callers fall back to terminate()/kill() only when this returns False.
"""

from __future__ import annotations

import subprocess
import sys
import time


def post_close(process: "subprocess.Popen", timeout: float = 10.0) -> bool:
    """Post WM_CLOSE to the process's windows and wait. True = it exited by itself."""
    if process.poll() is not None:
        return True
    if not sys.platform.startswith("win"):
        return False
    try:
        import ctypes
        from ctypes import wintypes

        user32 = ctypes.windll.user32
        WM_CLOSE = 0x0010
        pid = process.pid
        found = []

        @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
        def enum_window(hwnd, _lparam):
            owner = wintypes.DWORD()
            user32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
            if owner.value == pid:
                user32.PostMessageW(hwnd, WM_CLOSE, 0, 0)
                found.append(hwnd)
            return True

        user32.EnumWindows(enum_window, 0)
        if not found:
            return False
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if process.poll() is not None:
                return True
            time.sleep(0.05)
        return process.poll() is not None
    except Exception:
        return False
