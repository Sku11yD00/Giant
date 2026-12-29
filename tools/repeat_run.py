#!/usr/bin/env python3
"""Runs a program many times, a few at once, and counts how it ends: for what goes wrong once in a while.

  python tools/repeat_run.py [--runs 400] [--at-once N] [--seconds S] [--expect CODE] [--show] program [argument ...]

One run is tried first: when it does not end with CODE (default 0) within 20 s, no more are started. No run
is started after S seconds (default 900) or once one hung for a minute. Prints how many ran and the count of
each exit code. Exits with 1 when a run ended otherwise, or fewer than a tenth of them ran. On Windows a
program that crashes puts no window up (a debug runtime's own message may), its first window starts hidden, and
all it started ends with this script.
"""
import argparse
import collections
import concurrent.futures
import os
import subprocess
import sys
import time


def end_with_this_script():
    """Puts this process in a job object that ends all it started when it goes, however it goes."""
    import ctypes
    from ctypes import wintypes

    class Basic(ctypes.Structure):
        _fields_ = [("process_time", ctypes.c_int64), ("job_time", ctypes.c_int64), ("flags", wintypes.DWORD),
                    ("least", ctypes.c_size_t), ("most", ctypes.c_size_t), ("processes", wintypes.DWORD),
                    ("affinity", ctypes.c_size_t), ("priority", wintypes.DWORD), ("scheduling", wintypes.DWORD)]

    class Extended(ctypes.Structure):
        _fields_ = [("basic", Basic), ("io", ctypes.c_uint64 * 6), ("process_memory", ctypes.c_size_t),
                    ("job_memory", ctypes.c_size_t), ("peak_process", ctypes.c_size_t), ("peak_job", ctypes.c_size_t)]

    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.CreateJobObjectW.restype = wintypes.HANDLE
    kernel.GetCurrentProcess.restype = wintypes.HANDLE
    kernel.SetInformationJobObject.argtypes = [wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD]
    kernel.AssignProcessToJobObject.argtypes = [wintypes.HANDLE, wintypes.HANDLE]
    job = kernel.CreateJobObjectW(None, None)
    limits = Extended()
    limits.basic.flags = 0x2000  # JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
    if (not job or not kernel.SetInformationJobObject(job, 9, ctypes.byref(limits), ctypes.sizeof(limits)) or
            not kernel.AssignProcessToJobObject(job, kernel.GetCurrentProcess())):
        return None
    return job


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--runs", type=int, default=400)
    parser.add_argument("--at-once", type=int, default=max(1, min(8, os.cpu_count() or 1)))
    parser.add_argument("--seconds", type=float, default=900.0)
    parser.add_argument("--expect", type=int, default=0)
    parser.add_argument("--show", action="store_true", help="print what the first run ending otherwise wrote")
    parser.add_argument("program", nargs=argparse.REMAINDER)
    options = parser.parse_args()
    if options.program[:1] == ["--"]:
        del options.program[0]
    if not options.program or options.runs < 1 or options.at_once < 1:
        parser.error("a program, and at least one run at once, please")
    flags = 0
    startup = None
    if os.name == "nt":
        import ctypes
        ctypes.windll.kernel32.SetErrorMode(0x0001 | 0x0002)  # (no crash windows: the runs inherit it)
        flags = subprocess.CREATE_NO_WINDOW
        startup = subprocess.STARTUPINFO()
        startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
        startup.wShowWindow = subprocess.SW_HIDE
        job = end_with_this_script()  # (kept to the end: closed, it ends what is left)
        if not job:
            print("repeat_run: no job object: a run may outlive this script", file=sys.stderr)
    end = time.monotonic() + options.seconds

    def once(limit):
        if time.monotonic() > end:
            return None
        try:
            done = subprocess.run(options.program, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                  creationflags=flags, startupinfo=startup, timeout=limit, check=False)
        except subprocess.TimeoutExpired:
            return "hung", b""
        return done.returncode, done.stdout

    try:
        first = once(20)
    except OSError as error:
        print(f"repeat_run: {options.program[0]} cannot be run: {error}", file=sys.stderr)
        return 1
    if first is None or first[0] == "hung":
        print("repeat_run: the first run did not end by itself: no more started", file=sys.stderr)
        return 1
    counts = collections.Counter({first[0]: 1})
    wrong = first if first[0] != options.expect else None
    with concurrent.futures.ThreadPoolExecutor(options.at_once) as pool:
        for result in pool.map(once, [60] * (options.runs - 1 if wrong is None else 0)):
            if result is None:
                continue
            counts[result[0]] += 1
            if wrong is None and result[0] != options.expect:
                wrong = result
            if result[0] == "hung":
                end = 0.0
    ran = sum(counts.values())
    print(f"repeat_run: {ran} of {options.runs} runs")
    for code, count in counts.most_common():
        named = f" (0x{code & 0xFFFFFFFF:08X})" if isinstance(code, int) and not 0 <= code < 256 else ""
        print(f"repeat_run: {count} ended with {code}{named}")
    if wrong is not None and options.show:
        print(f"repeat_run: what one of them wrote:\n{wrong[1].decode(errors='replace')}")
    if ran * 10 < options.runs and wrong is None:
        print("repeat_run: too few runs in the time given", file=sys.stderr)
        return 1
    if wrong is not None:
        print(f"repeat_run: not every run ended with {options.expect}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
