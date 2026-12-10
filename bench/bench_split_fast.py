# -*- coding: utf-8 -*-
"""bench_split_fast.py —— splitfast 新切分路径的人读基准 + 新旧对照。

硬阈值验收在 acceptance/accept.py（make accept）；本脚本供 `make bench`
日常观察，输出各口径 best/median，并做一次正确性断言。所有计时均为
perf_counter 墙钟、best-of 多次采样；机器负载高时看 best。
"""
import ctypes
import os
import statistics
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "python"))

import splitfast  # noqa: E402
import perf3  # noqa: E402


def fixture(n: int) -> bytes:
    return ",".join("seg%017d" % i for i in range(n)).encode("ascii")


def stats(fn, warmup=5, samples=31):
    for _ in range(warmup):
        fn()
    ts = []
    for _ in range(samples):
        t0 = time.perf_counter()
        fn()
        ts.append((time.perf_counter() - t0) * 1e6)
    ts.sort()
    return ts[0], statistics.median(ts)


def main() -> int:
    print("splitfast 基准（impl=%s）" % splitfast.LIB.sf_impl_name().decode())
    print("题面硬线：2000 段 <= 10 µs（e2e best）；200000 段 <= 1000 µs（e2e best）\n")
    all_ok = True
    for n, limit_us in ((2000, 10.0), (20000, None), (200000, 1000.0)):
        data = fixture(n)
        ref = data.split(b",")
        with splitfast.split_fast(data, ",") as r:
            assert r.count == n and r.to_list() == ref, "correctness N=%d" % n

        def e2e():
            with splitfast.split_fast(data, ",") as r:
                return r.count

        b, m = stats(e2e, warmup=7 if n <= 2000 else 3,
                     samples=61 if n <= 2000 else 21)
        arr = (splitfast._U32 * (n + 1))()
        lib = splitfast.LIB

        def kern():
            return lib.sf_scan_ends(data, len(data), ord(","), arr, n)

        kb, km = stats(kern, warmup=7 if n <= 2000 else 3,
                       samples=61 if n <= 2000 else 21)
        with splitfast.split_packed(data, ",") as blob:
            assert blob.to_list() == ref

        def blob_e2e():
            with splitfast.split_packed(data, ",") as r:
                return r.count

        bb, bm = stats(blob_e2e, warmup=5, samples=31 if n <= 2000 else 11)

        gate = ""
        if limit_us is not None:
            ok = b <= limit_us
            all_ok = all_ok and ok
            gate = "  GATE %s (best %.2f vs %.0f)" % ("PASS" if ok else "FAIL", b, limit_us)
        print("N=%-7d L=%-8d | index e2e best=%8.3f med=%8.3f µs | kernel best=%8.3f | "
              "blob best=%8.3f%s" % (n, len(data), b, m, kb, bb, gate))

    # 旧 p3_split 逐段 malloc 对照（2000 / 200000）；只计时切分本身，
    # 逐段 free（经 ctypes）放在计时外，避免绑定释放开销污染对比。
    print("\n旧 p3_split（每段一次 malloc，仅计切分）对照：")
    old_lib = perf3._LIB
    for n in (2000, 200000):
        data = fixture(n)
        arr = (ctypes.c_void_p * (n + 1))()

        def split_only():
            return old_lib.p3_split(data, ord(","), arr, n + 1)

        def cleanup(got):
            for i in range(got):
                splitfast.LIB.sf_seg_free(ctypes.c_void_p(arr[i]))
                arr[i] = None

        for _ in range(2):
            cleanup(split_only())
        samples = 9 if n <= 2000 else 5
        ts = []
        for _ in range(samples):
            t0 = time.perf_counter()
            got = split_only()
            ts.append((time.perf_counter() - t0) * 1e6)
            cleanup(got)
        ts.sort()
        print("  old p3_split N=%-7d best=%9.1f med=%9.1f µs（%d 次 malloc）"
              % (n, ts[0], statistics.median(ts), n))

    print("\n基准正确性：全档 bytes.split 对拍通过。")
    print("硬线结论：%s" % ("全部达标" if all_ok else "有未达标档"))
    return 0 if all_ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
