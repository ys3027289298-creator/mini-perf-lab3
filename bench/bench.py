# -*- coding: utf-8 -*-
"""基线。"""
import os
import sys
import time
import ctypes

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "python"))
import perf3


def timed(fn, *a):
    t0 = time.perf_counter()
    fn(*a)
    return time.perf_counter() - t0


class _Mallinfo2(ctypes.Structure):
    _fields_ = [(name, ctypes.c_size_t) for name in (
        "arena", "ordblks", "smblks", "hblks", "hblkhd",
        "usmblks", "fsmblks", "uordblks", "fordblks", "keepcost",
    )]


def heap_bytes():
    """当前进程堆占用（glibc mallinfo2 的 uordblks），拿不到时返回 None。"""
    return libc.mallinfo2().uordblks


try:
    libc = ctypes.CDLL("libc.so.6")
    libc.mallinfo2.restype = _Mallinfo2
except Exception:
    libc = None
    heap_bytes = lambda: None


def gen(n, seed):
    out = []
    x = seed
    for _ in range(n):
        x = (x * 1103515245 + 12345) & 0xFFFFFFFF
        out.append(chr(ord("a") + (x >> 16) % 26))
    return "".join(out)


LEV_BUDGET_MS = {1000: 3.0}


def bench_levenshtein():
    print("levenshtein（两个串各封送一次）")
    ok = True
    for n in range(1000, 10001, 1000):
        a, b = gen(n, 1), gen(n, 2)
        h0 = heap_bytes()
        dt = timed(perf3.levenshtein, a, b)
        h1 = heap_bytes()
        d = perf3.levenshtein(a, b)
        budget = LEV_BUDGET_MS.get(n, 300.0)
        print(f"  n={n:5d}  d={d:5d}  {dt*1e3:8.2f} ms  "
              f"heap_delta={'n/a' if h0 is None else h1 - h0}")
        if dt * 1e3 > budget or (h0 is not None and h1 - h0 > 0):
            ok = False
    a, b = gen(5000, 3), gen(10000, 4)
    h0 = heap_bytes()
    dt = timed(perf3.levenshtein, a, b)
    h1 = heap_bytes()
    print(f"  5000 vs 10000  d={perf3.levenshtein(a, b):5d}  {dt*1e3:8.2f} ms  "
          f"heap_delta={'n/a' if h0 is None else h1 - h0}")
    if dt * 1e3 > 300.0:
        ok = False
    if h0 is not None and h1 - h0 > 0:
        ok = False
    if perf3.levenshtein(a, a) != 0:
        ok = False
    print("  满足指标" if ok else "  未达标")
    return ok


def main():
    n = 2000
    line = ",".join("k%d" % i for i in range(n))
    print("parts =", n)
    print(f"  strlen     {timed(perf3.strlen, line)*1e3:8.2f} ms")
    print(f"  split      {timed(perf3.split, line, ',')*1e3:8.2f} ms")
    print(f"  rev        {timed(perf3.rev, line)*1e3:8.2f} ms")
    print(f"  rle        {timed(perf3.rle, line)*1e3:8.2f} ms")
    print(f"  hash       {timed(perf3.hash_fnv, line)*1e3:8.2f} ms")
    print()
    print("逐条调用：上面每次调用都过一次封送")
    print()
    return 0 if bench_levenshtein() else 1


if __name__ == "__main__":
    sys.exit(main())
