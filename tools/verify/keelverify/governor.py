"""The machine: how much it can take now, and which of its processors to stay off.

More jobs are not more throughput. A build that takes every logical processor while three other sessions
build beside it makes all four slower and makes tests that wait on a thread fail for load alone; and one
processor core of the owner's machine is known to crash what runs on it (the ledger's machine.json names
it). So the number of jobs is decided each time from what the machine is doing, not from how many
processors it has, and a failure seen under load is tried once more alone before it is called a failure.
"""
import ctypes
import os
import shutil
import subprocess
import time

BUILDERS = ("cl.exe", "clang-cl.exe", "link.exe", "lld-link.exe", "ninja.exe", "ctest.exe", "cmake.exe")
GB_PER_COMPILE = 1.0   # an allowance per compiler process, not a measurement: it only bites when memory is short


def allowed_processors(avoid):
    count = os.cpu_count() or 1
    return [index for index in range(count) if index not in set(avoid or [])]


def stay_off(avoid):
    """Restricts this process, and everything it starts, to the processors not in `avoid`. Returns the
    number it may use. Does nothing off Windows or when nothing is to be avoided."""
    allowed = allowed_processors(avoid)
    if not avoid or os.name != "nt":
        return len(allowed)
    mask = 0
    for index in allowed:
        mask |= 1 << index
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.GetCurrentProcess.restype = ctypes.c_void_p
    kernel.SetProcessAffinityMask.argtypes = [ctypes.c_void_p, ctypes.c_size_t]
    if not kernel.SetProcessAffinityMask(kernel.GetCurrentProcess(), mask):
        return os.cpu_count() or 1
    return len(allowed)


class _MemoryStatus(ctypes.Structure):
    _fields_ = [("length", ctypes.c_ulong), ("load", ctypes.c_ulong), ("total", ctypes.c_ulonglong),
                ("available", ctypes.c_ulonglong), ("total_page", ctypes.c_ulonglong),
                ("available_page", ctypes.c_ulonglong), ("total_virtual", ctypes.c_ulonglong),
                ("available_virtual", ctypes.c_ulonglong), ("extended", ctypes.c_ulonglong)]


def _cpu_times():
    idle, kernel_time, user = ctypes.c_ulonglong(), ctypes.c_ulonglong(), ctypes.c_ulonglong()
    ctypes.windll.kernel32.GetSystemTimes(ctypes.byref(idle), ctypes.byref(kernel_time), ctypes.byref(user))
    return idle.value, kernel_time.value + user.value


def snapshot(disk_path=None, sample_seconds=0.4):
    """What the machine is doing: the share of processor time in use, free memory, other builds and tests
    running, and free disk. Every field is None where it cannot be measured."""
    state = {"cpu_busy": None, "memory_free_gb": None, "others": {}, "disk_free_gb": None,
             "processors": os.cpu_count() or 1}
    if os.name == "nt":
        try:
            idle0, total0 = _cpu_times()
            time.sleep(sample_seconds)
            idle1, total1 = _cpu_times()
            if total1 > total0:
                state["cpu_busy"] = round(1.0 - (idle1 - idle0) / (total1 - total0), 3)
            status = _MemoryStatus()
            status.length = ctypes.sizeof(_MemoryStatus)
            ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(status))
            state["memory_free_gb"] = round(status.available / 2**30, 1)
            listed = subprocess.run(["tasklist", "/fo", "csv", "/nh"], capture_output=True, text=True, errors="replace").stdout
            for line in listed.splitlines():
                name = line.split('","')[0].strip('"').lower()
                if name in BUILDERS:
                    state["others"][name] = state["others"].get(name, 0) + 1
        except (OSError, AttributeError, ValueError):
            pass
    if disk_path:
        try:
            state["disk_free_gb"] = round(shutil.disk_usage(disk_path).free / 2**30, 1)
        except OSError:
            pass
    return state


def jobs(state, usable, kind="build"):
    """How many jobs to start now. `usable` is the processors this process may use (stay_off)."""
    free = usable
    if state.get("cpu_busy") is not None:
        free = min(free, max(1, round(state["processors"] * (1.0 - state["cpu_busy"]))))
    if state.get("memory_free_gb") is not None:
        free = min(free, max(1, int(state["memory_free_gb"] / GB_PER_COMPILE)))
    others = sum(count for name, count in state.get("others", {}).items() if name in ("ninja.exe", "ctest.exe"))
    if others:
        free = max(2, free // (others + 1))   # a fair share: somebody else is building or testing
    if kind == "test":
        return max(1, min(6, free // 4))       # a test may start threads of its own; never the whole machine
    return max(2, min(usable, free))


def loaded(state):
    """Whether a failure seen now could be the machine's: other builds or tests running, or little left."""
    others = sum(state.get("others", {}).values())
    busy = state.get("cpu_busy")
    short = state.get("memory_free_gb") is not None and state["memory_free_gb"] < 4
    return bool(others) or (busy is not None and busy > 0.85) or short


def describe(state, build_jobs, test_jobs, avoided):
    parts = []
    if state.get("cpu_busy") is not None:
        parts.append("%d %% of the processors busy" % round(100 * state["cpu_busy"]))
    if state.get("memory_free_gb") is not None:
        parts.append("%.0f GB of memory free" % state["memory_free_gb"])
    if state.get("disk_free_gb") is not None:
        parts.append("%.0f GB of disk free" % state["disk_free_gb"])
    if state.get("others"):
        parts.append("beside " + ", ".join("%d %s" % (count, name) for name, count in sorted(state["others"].items())))
    if avoided:
        parts.append("staying off processors %s" % ", ".join(str(index) for index in avoided))
    return "machine: %s -> %d build jobs, %d test jobs" % ("; ".join(parts) or "not measured", build_jobs, test_jobs)


def hardware_errors_since(started):
    """How many corrected processor-core errors Windows logged since `started` (a time.time() value), or
    None when the log cannot be read. Asked only after a failure: it takes a second or two."""
    if os.name != "nt":
        return None
    when = time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(started))
    script = ("(Get-WinEvent -FilterHashtable @{LogName='System'; ProviderName='Microsoft-Windows-WHEA-Logger'; "
              "Id=19; StartTime=(Get-Date '%s')} -ErrorAction SilentlyContinue | Measure-Object).Count" % when)
    try:
        found = subprocess.run(["powershell", "-NoProfile", "-Command", script], capture_output=True, text=True, timeout=30)
        return int(found.stdout.strip() or 0)
    except (OSError, ValueError, subprocess.TimeoutExpired):
        return None
