import ctypes
import os
import sys
import threading
from ctypes import wintypes

class STARTUPINFO(ctypes.Structure):
    _fields_ = [
        ('cb', wintypes.DWORD), ('lpReserved', wintypes.LPWSTR), ('lpDesktop', wintypes.LPWSTR),
        ('lpTitle', wintypes.LPWSTR), ('dwX', wintypes.DWORD), ('dwY', wintypes.DWORD),
        ('dwXSize', wintypes.DWORD), ('dwYSize', wintypes.DWORD), ('dwXCountChars', wintypes.DWORD),
        ('dwYCountChars', wintypes.DWORD), ('dwFillAttribute', wintypes.DWORD),
        ('dwFlags', wintypes.DWORD), ('wShowWindow', wintypes.WORD), ('cbReserved2', wintypes.WORD),
        ('lpReserved2', ctypes.c_char_p), ('hStdInput', wintypes.HANDLE),
        ('hStdOutput', wintypes.HANDLE), ('hStdError', wintypes.HANDLE)
    ]

class PROCESS_INFORMATION(ctypes.Structure):
    _fields_ = [
        ('hProcess', wintypes.HANDLE), ('hThread', wintypes.HANDLE),
        ('dwProcessId', wintypes.DWORD), ('dwThreadId', wintypes.DWORD)
    ]

class SECURITY_ATTRIBUTES(ctypes.Structure):
    _fields_ = [('nLength', wintypes.DWORD), ('lpSecurityDescriptor', ctypes.c_void_p), ('bInheritHandle', wintypes.BOOL)]

def run_qt_app(args, cwd, timeout_ms=30000):
    kernel32 = ctypes.windll.kernel32
    hRead, hWrite = wintypes.HANDLE(), wintypes.HANDLE()
    sa = SECURITY_ATTRIBUTES()
    sa.nLength = ctypes.sizeof(sa)
    sa.bInheritHandle = True
    kernel32.CreatePipe(ctypes.byref(hRead), ctypes.byref(hWrite), ctypes.byref(sa), 0)
    kernel32.SetHandleInformation(hRead, 1, 0)

    si = STARTUPINFO()
    si.cb = ctypes.sizeof(si)
    si.lpDesktop = r'WinSta0\Default'
    si.dwFlags = 0x00000100  # STARTF_USESTDHANDLES
    si.hStdOutput = hWrite
    si.hStdError = hWrite

    pi = PROCESS_INFORMATION()
    exe = os.path.abspath(args[0])
    cmd = ' '.join(f'"{a}"' if ' ' in a else a for a in args)

    ok = kernel32.CreateProcessW(
        exe, cmd, None, None, True,
        0, None, cwd,
        ctypes.byref(si), ctypes.byref(pi)
    )
    kernel32.CloseHandle(hWrite)

    if not ok:
        kernel32.CloseHandle(hRead)
        raise RuntimeError(f"CreateProcess failed: {kernel32.GetLastError()}")

    chunks = []
    def reader():
        buf = ctypes.create_string_buffer(65536)
        nRead = wintypes.DWORD()
        while kernel32.ReadFile(hRead, buf, 65536, ctypes.byref(nRead), None) and nRead.value > 0:
            chunks.append(buf.raw[:nRead.value])
        kernel32.CloseHandle(hRead)

    t = threading.Thread(target=reader)
    t.start()

    kernel32.WaitForSingleObject(pi.hProcess, timeout_ms)
    code = wintypes.DWORD()
    kernel32.GetExitCodeProcess(pi.hProcess, ctypes.byref(code))
    kernel32.CloseHandle(pi.hProcess)
    kernel32.CloseHandle(pi.hThread)

    t.join(timeout=5)
    out = b''.join(chunks).decode('utf-8', errors='replace')
    return code.value, out

if __name__ == '__main__':
    root = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
    exe = os.path.join(root, 'build-ui', 'ui', 'akseq-qt.exe')
    song = os.path.join(root, 'FF7PSF', '101 The Prelude.minipsf')
    
    print(f"Running --selftest-edit on {exe}...")
    code, out = run_qt_app([exe, '--selftest-edit', song], cwd=root)
    print(f"Exit code: {code}")
    
    fails = []
    passes = []
    for line in out.splitlines():
        if 'FAIL' in line:
            fails.append(line)
        elif 'PASS' in line:
            passes.append(line)
        if 'effect rack' in line:
            print(f"  {line}")
            
    print(f"\nTotal passes: {len(passes)}, Total fails: {len(fails)}")
    if fails or code != 0:
        print(f"FAILURES in selftest-edit: code={code}")
        for f in fails:
            print(f"  {f}")
        sys.exit(1)

    print(f"\nRunning --selftest-ui on {exe}...")
    code, out = run_qt_app([exe, '--selftest-ui', '--exit-after', '5000', song], cwd=root)
    print(f"Exit code: {code}")
    fails = []
    passes = []
    for line in out.splitlines():
        if 'FAIL' in line:
            fails.append(line)
        elif 'PASS' in line:
            passes.append(line)
    print(f"Total passes: {len(passes)}, Total fails: {len(fails)}")
    if fails or code != 0:
        print(f"FAILURES in selftest-ui: code={code}")
        for f in fails:
            print(f"  {f}")
        sys.exit(1)

    print("\nALL BATTERY CHECKS PASSED!")
    sys.exit(0)
