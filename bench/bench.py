# -*- coding: utf-8 -*-
"""基线。"""
import os
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "python"))
import perf3


def timed(fn, *a):
    t0 = time.perf_counter()
    fn(*a)
    return time.perf_counter() - t0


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


if __name__ == "__main__":
    main()
