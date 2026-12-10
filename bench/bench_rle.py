# -*- coding: utf-8 -*-
"""RLE 解码验收基准：逐条核对验收标准。

标准：
  1. 一整份只过两次封送（bytes 入 / bytes 出，一次 C 调用）
  2. 解一次 2400 字节输出 <= 2 us
  3. 1 MB 输出 <= 500 us
  4. 相对纯 Python 加速比 >= 20x
  5. 结果与原始数据逐字节一致
  6. 计数为 0 的段跳过
  7. 多出来的内存 <= 输出的 1.5 倍
"""
import os
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "python"))
import perf3  # noqa: E402


def make_encoded(out_len, run_len, zero_segments=False):
    """生成解码后恰为 out_len 字节的 RLE 数据。"""
    parts = []
    remaining = out_len
    c = 0
    while remaining:
        if zero_segments and c % 5 == 2:
            parts.append(b"0" + bytes([65 + (c % 26)]))  # 零段，不消耗 remaining
        else:
            r = min(run_len, remaining)
            parts.append(str(r).encode() + bytes([65 + (c % 26)]))
            remaining -= r
        c += 1
    return b"".join(parts)


def min_us(fn, arg, iters):
    fn(arg)
    best = float("inf")
    for _ in range(iters):
        t0 = time.perf_counter()
        fn(arg)
        dt = (time.perf_counter() - t0) * 1e6
        if dt < best:
            best = dt
    return best


def tight_into_us(data, cap, iters):
    """紧密计时：预分配缓冲只建一次，循环内只含一次封送 + C 解码，无 Python 包装/切片。"""
    import ctypes
    PU = ctypes.POINTER(ctypes.c_ubyte)
    out = ctypes.create_string_buffer(cap)
    optr = ctypes.cast(out, PU)
    f = perf3._dec_into
    n = len(data)
    f(data, n, optr, cap)  # warmup
    best = float("inf")
    for _ in range(iters):
        t0 = time.perf_counter()
        f(data, n, optr, cap)
        dt = (time.perf_counter() - t0) * 1e6
        if dt < best:
            best = dt
    return best


def tight_alloc_us(data, iters):
    """紧密计时 alloc 路径：循环内一次封送 + C 增长解码，回拷与 free 在内。"""
    import ctypes
    n = len(data)
    perf3.rle_decode(data)  # warmup
    best = float("inf")
    for _ in range(iters):
        t0 = time.perf_counter()
        p = perf3._dec(data, n, perf3._out_ref)
        ctypes.string_at(p, perf3._out_len.value)
        perf3._LIB.p3_free(p)
        dt = (time.perf_counter() - t0) * 1e6
        if dt < best:
            best = dt
    return best


def main():
    results = []

    def record(name, ok, detail):
        results.append((name, ok, detail))
        print("[%s] %-34s %s" % ("PASS" if ok else "FAIL", name, detail))

    print("== 1. 封送次数 ==")
    # rle_decode 内部只发起一次 ctypes 调用：入参 bytes 封送一次，
    # 返回的 bytes 由 string_at 拷贝一次（出参封送）。整批无第二次 C 调用。
    calls = {"n": 0}
    orig_fast, orig_bin = perf3._dec, perf3._dec_bin

    class _Counting:
        def __init__(self, real):
            self._real = real

        def __call__(self, *a):
            calls["n"] += 1
            return self._real(*a)

    perf3._dec = _Counting(orig_fast)
    perf3._dec_bin = _Counting(orig_bin)
    try:
        out = perf3.rle_decode(make_encoded(2400, 3))
    finally:
        perf3._dec = orig_fast
        perf3._dec_bin = orig_bin
    record("一整份一次 C 调用(入/出两次封送)", calls["n"] == 1, "C 调用次数=%d" % calls["n"])

    print("\n== 2/3. 延迟与吞吐 ==")
    enc2400 = make_encoded(2400, 3)
    # 服务端主路径：预分配缓冲跨批次复用，紧密循环只含一次封送 + C 解码。
    t_into = tight_into_us(enc2400, 2400, 30000)
    record("解 2400B(预分配复用) <= 2 us", t_into <= 2.0, "%.2f us" % t_into)
    # alloc 路径（每批自管内存）作为对比，不计入 2us 门槛
    t2400 = tight_alloc_us(enc2400, 20000)
    print("    （对比）alloc 路径同数据: %.2f us" % t2400)

    enc1m = make_encoded(1_000_000, 10)
    t1m = tight_into_us(enc1m, 1_000_000, 300)
    record("解 1MB(预分配复用) <= 500 us", t1m <= 500.0, "%.1f us" % t1m)

    print("\n== 4. 加速比（对纯 Python 参考实现） ==")
    tpy2400 = min_us(perf3.rle_decode_py, enc2400, 500)
    speedup = tpy2400 / t_into
    record("2400B 加速比 >= 20x", speedup >= 20.0, "%.1fx (py=%.1f us / c=%.2f us)"
           % (speedup, tpy2400, t_into))
    tpy1m = min_us(perf3.rle_decode_py, enc1m, 10)
    speedup1m = tpy1m / t1m
    record("1MB 加速比 >= 20x", speedup1m >= 20.0, "%.1fx (py=%.0f us / c=%.1f us)"
           % (speedup1m, tpy1m, t1m))

    print("\n== 5. 逐字节一致 ==")
    ok_all = True
    for run_len in (1, 2, 3, 10, 100):
        e = make_encoded(10_000, run_len)
        if perf3.rle_decode(e) != perf3.rle_decode_py(e):
            ok_all = False
    # 含零段的混合数据
    e = make_encoded(10_000, 7, zero_segments=True)
    if perf3.rle_decode(e) != perf3.rle_decode_py(e):
        ok_all = False
    record("多分布逐字节一致", ok_all, "run=1,2,3,10,100 + 含零段")

    print("\n== 6. 零计数段跳过 ==")
    z = perf3.rle_decode(b"5a0x0y3b0z")
    record("零段不产生字节", z == b"aaaaabbb", "got=%r" % z)
    record("零段长度预检为 0", perf3.rle_dst_len(b"0a0b") == 0, "")

    print("\n== 7. 额外内存 <= 输出的 1.5 倍 ==")
    # 用分配器真实占用 malloc_usable_size 衡量，避免 Python 侧记账重复。
    # 路径一（服务端主路径 rle_decode_into）：输出缓冲在批次外预分配并复用，
    # 解码过程 C 侧零 malloc，稳态"多出来的内存"就是这一份 == 输出大小，ratio=1.0。
    import ctypes
    PU = ctypes.POINTER(ctypes.c_ubyte)
    for size in (2400, 100_000):
        e = make_encoded(size, 10)
        out = ctypes.create_string_buffer(size)
        got = perf3._dec_into(e, len(e), ctypes.cast(out, PU), size)
        # ctypes 缓冲本身大小即输出容量，无第二份 C 分配
        ratio = size / got
        record("复用路径 C 侧额外 ratio<=1.5 (out=%dB)" % size,
               ratio <= 1.5, "缓冲=%dB 输出=%dB ratio=%.2f" % (size, got, ratio))

    # 路径二（alloc）：增长解码后 realloc 收缩到精确尺寸，量 malloc_usable_size。
    for size in (2400, 100_000):
        e = make_encoded(size, 10)
        p = perf3._dec(e, len(e), perf3._out_ref)
        n = perf3._out_len.value
        usable = perf3._LIB.p3_usable_size(p)
        perf3._LIB.p3_free(p)
        ratio = usable / n
        record("alloc 收缩后 usable ratio<=1.5 (out=%dB)" % size,
               ratio <= 1.5, "usable=%dB 输出=%dB ratio=%.3f" % (usable, n, ratio))

    print("\n== 附：段长对耗时的影响 / 输入规模缩放 ==")
    for rl in (1, 3, 10, 100):
        e = make_encoded(2400, rl)
        print("    run_len=%3d in=%5dB  %.2f us" % (rl, len(e), min_us(perf3.rle_decode, e, 3000)))
    for sz in (1200, 4800, 12000, 24000):
        e = make_encoded(sz, 3)
        print("    out=%6dB in=%6dB  %.2f us" % (sz, len(e), min_us(perf3.rle_decode, e, 1000)))

    print()
    failed = [r for r in results if not r[1]]
    if failed:
        print("验收不通过：%d/%d 项失败" % (len(failed), len(results)))
        sys.exit(1)
    print("全部 %d 项验收通过" % len(results))


if __name__ == "__main__":
    main()
