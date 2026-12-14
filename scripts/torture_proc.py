"""What the torture runners need from the OS, on each one (WO-157).

script_torture.py and native_torture.py run one hostile case per process and
report what became of it: how much memory it took, and how it ended. Both
asked POSIX alone (`ps`, a negative return code for a signal), so neither ran
on Windows. Standard library only: ctypes on Windows, `ps` elsewhere.
"""
from __future__ import annotations

import os
import signal
import subprocess
import sys

WINDOWS = sys.platform == "win32"

# How a Windows process ends when something kills it: its exit code is the
# exception's NTSTATUS. abort() exits with 3. Named as the SDK names them.
_NTSTATUS = {
    0xC0000005: "ACCESS_VIOLATION",
    0xC000001D: "ILLEGAL_INSTRUCTION",
    0xC0000025: "NONCONTINUABLE_EXCEPTION",
    0xC000008C: "ARRAY_BOUNDS_EXCEEDED",
    0xC0000094: "INTEGER_DIVIDE_BY_ZERO",
    0xC0000095: "INTEGER_OVERFLOW",
    0xC00000FD: "STACK_OVERFLOW",
    0xC0000374: "HEAP_CORRUPTION",
    0xC0000409: "STACK_BUFFER_OVERRUN",   # also __fastfail and a failed CRT check
    0xC0000417: "INVALID_CRUNTIME_PARAMETER",
    0x80000003: "BREAKPOINT",
    0xE06D7363: "CPP_EXCEPTION",          # a C++ exception nothing caught
}
_ABORT_EXIT = 3


def crash_name(rc: int | None) -> str | None:
    """The name of what killed a process that ended with `rc`, or None if it
    exited by itself (any code, 0 or not)."""
    if rc is None:
        return None
    if not WINDOWS:
        return signal.Signals(-rc).name if rc < 0 else None
    code = rc & 0xFFFFFFFF
    if code in _NTSTATUS:
        return _NTSTATUS[code]
    if code == _ABORT_EXIT:
        return "abort"
    if code & 0xC0000000 == 0xC0000000:   # any other error-severity NTSTATUS
        return f"NTSTATUS 0x{code:08X}"
    return None


if WINDOWS:
    import ctypes
    from ctypes import wintypes

    class _Counters(ctypes.Structure):   # PROCESS_MEMORY_COUNTERS
        _fields_ = [("cb", wintypes.DWORD), ("PageFaultCount", wintypes.DWORD),
                    ("PeakWorkingSetSize", ctypes.c_size_t), ("WorkingSetSize", ctypes.c_size_t),
                    ("QuotaPeakPagedPoolUsage", ctypes.c_size_t), ("QuotaPagedPoolUsage", ctypes.c_size_t),
                    ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t), ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
                    ("PagefileUsage", ctypes.c_size_t), ("PeakPagefileUsage", ctypes.c_size_t)]

    _kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    _kernel32.OpenProcess.restype = wintypes.HANDLE
    _kernel32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    _kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
    _kernel32.K32GetProcessMemoryInfo.argtypes = [wintypes.HANDLE, ctypes.POINTER(_Counters), wintypes.DWORD]
    _QUERY = 0x1000 | 0x0010   # PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ


def rss_mb(pid: int) -> float:
    """The process's resident memory in MB (its working set on Windows); 0
    once it has gone."""
    if WINDOWS:
        h = _kernel32.OpenProcess(_QUERY, False, pid)
        if not h:
            return 0.0
        try:
            c = _Counters()
            c.cb = ctypes.sizeof(c)
            ok = _kernel32.K32GetProcessMemoryInfo(h, ctypes.byref(c), c.cb)
            return c.WorkingSetSize / (1024 * 1024) if ok else 0.0
        finally:
            _kernel32.CloseHandle(h)
    out = subprocess.run(["ps", "-o", "rss=", "-p", str(pid)], capture_output=True, text=True).stdout
    return int(out.split()[0]) / 1024 if out.split() else 0.0


def child_env(home: str) -> dict:
    """The environment for a case: its own home, so nothing it writes lands
    in the user's. Windows finds home in USERPROFILE, not HOME."""
    env = dict(os.environ, HOME=home)
    if WINDOWS:
        env["USERPROFILE"] = home
    return env
