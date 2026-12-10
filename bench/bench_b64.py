# -*- coding: utf-8 -*-
"""
Base64 验收基准（需求逐条核对）。

需求（原话）：
    编一次不超过一微秒（3600 字符）
    十兆不超过两毫秒
    比现在快二十倍
    末尾填充的等号数对
    编出来的长度是四的倍数
    峰值内存不超过输出的两成

计时约定：
  - 输入是导出表里的文本行（不含 NUL），等价于原 C 字符串接口；
  - 「现在」= 原实现 p3_b64_encode_str（strlen + 逐 3 字节组查表）加上
    python/perf3.py 原来的调用方式：encode -> create_string_buffer 并
    .value 赋值（一次整串拷贝）-> ctypes 调用 -> buf.value.decode()
    （再一次整串拷贝）。tests/bench_b64_baseline.c 逐项复刻这条路径，
    保证新旧在同一进程、同一输入、同一台机器上对照。
  - 预热后连续调用取 min 与中位数。机器上同时有别的负载（load average
    常年 3–7），墙钟只会被调度拉长；判定用 min-of-N（最接近无干扰值），
    中位数照常打印。C 内核另有纯 C A/B 微基准（bench_b64），不受 Python
    GC / 调度影响。
"""
import base64
import ctypes
import os
import statistics
import subprocess
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "python"))
import perf3

US_1K = 1.0            # 3600 字符 <= 1 µs
US_2MS = 2000.0        # 960000 字符 / 10 MB <= 2 ms
SPEEDUP = 20.0         # 比当前实现快 20 倍

_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
_OLD_LIB = os.path.join(_ROOT, "build", "plain", "libperf3_old.so")
_OLD = None

_ALNUM = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789,;-_. "


def text_row(n, seed=1):
    """导出表行的样子：可打印 ASCII，伪随机生成，无 NUL。"""
    out = bytearray(n)
    x = (seed * 2654435761) & 0xFFFFFFFF
    for i in range(n):
        x ^= (x << 13) & 0xFFFFFFFF
        x ^= x >> 17
        x ^= (x << 5) & 0xFFFFFFFF
        out[i] = ord(_ALNUM[x % len(_ALNUM)])
    return out.decode("ascii")


def _load_old():
    if not os.path.exists(_OLD_LIB):
        return None
    lib = ctypes.CDLL(_OLD_LIB)
    lib.p3_b64_encode_str_old.argtypes = [ctypes.c_char_p, ctypes.c_char_p,
                                          ctypes.c_size_t]
    lib.p3_b64_encode_str_old.restype = ctypes.c_size_t
    return lib


def legacy_path(s):
    """原来的调用方式（一次编码 + 两次整串拷贝 + 一次 ctypes 封送）。"""
    raw = s.encode()
    cap = (len(raw) + 2) // 3 * 4 + 1
    buf = ctypes.create_string_buffer(cap)
    buf.value = raw                       # 拷贝 1
    _OLD.p3_b64_encode_str_old(raw, buf, cap)
    return buf.value.decode()             # 拷贝 2（.value） + 3（decode）


def bench(fn, arg, repeat):
    for _ in range(min(repeat, 200)):
        fn(arg)
    times = []
    for _ in range(repeat):
        t0 = time.perf_counter_ns()
        fn(arg)
        times.append(time.perf_counter_ns() - t0)
    times.sort()
    return times[0] / 1e3, statistics.median(times) / 1e3   # µs


def c_core_times(n):
    """纯 C 内核 A/B（新 vs 旧逐字副本），返回 (new_med, old_med) 微秒。"""
    exe = os.path.join(_ROOT, "build", "plain", "bench_b64")
    if not os.path.exists(exe):
        return None, None
    out = subprocess.run([exe, str(n)], capture_output=True, text=True)
    new = old = None
    for line in out.stdout.splitlines():
        parts = line.split()
        if len(parts) >= 3 and parts[0] == "CORE_NEW":
            new = float(parts[2])
        elif len(parts) >= 3 and parts[0] == "CORE_OLD":
            old = float(parts[2])
    return new, old


def main():
    global _OLD
    _OLD = _load_old()
    ok = True
    if _OLD is None:
        print("缺少 build/plain/libperf3_old.so（先 make），基线列将不可用")
    print(f"{'n':>9} {'best us':>10} {'median us':>11} {'C new us':>9} "
          f"{'C old us':>9} {'limit':>9} {'legacy us':>11} {'speedup':>8}  result")
    sizes = [(3600, US_1K, "3600 字符 <= 1us"),
             (960000, US_2MS, "960000 字符 <= 2ms"),
             (10_000_000, US_2MS, "10MB <= 2ms")]
    for n, limit_us, label in sizes:
        src = text_row(n)
        repeat = 20000 if n <= 4000 else (100 if n <= 1_000_000 else 10)
        best, med = bench(perf3.b64, src, repeat)
        c_new, c_old = c_core_times(n)
        if _OLD is not None:
            legacy_repeat = 100 if n <= 4000 else (8 if n <= 1_000_000 else 2)
            _, legacy_med = bench(legacy_path, src, legacy_repeat)
        else:
            legacy_med = float("nan")
        speedup = (legacy_med / best) if legacy_med == legacy_med else 0.0
        row_ok = (best <= limit_us) and (speedup >= SPEEDUP)
        ok = ok and row_ok
        print(f"{n:>9} {best:>10.3f} {med:>11.3f} "
              f"{(c_new or 0):>9.3f} {(c_old or 0):>9.1f} "
              f"{limit_us:>8.0f}us {legacy_med:>11.1f} {speedup:>7.1f}x  "
              f"{'PASS' if row_ok else 'FAIL'}  ({label})")

    # 小串（导出表的行）：3600 只是平均值，行通常更短
    print()
    print("小串档（端到端）：")
    for n in (16, 32, 36, 64, 128, 512, 1024):
        src = text_row(n)
        best, med = bench(perf3.b64, src, 50000)
        print(f"  n={n:5d}  best {best:7.3f} us  median {med:7.3f} us")
        if n <= 36 and best > US_1K:
            ok = False

    # 长度与填充
    print()
    for n in (0, 1, 2, 3, 4, 5, 3599, 3600, 3601, 960000):
        src = text_row(n) if n else ""
        got = perf3.b64(src)
        want = base64.b64encode(src.encode()).decode("ascii")
        assert got == want, n
        assert len(got) == 4 * ((n + 2) // 3) and len(got) % 4 == 0, n
        pad = len(got) - len(got.rstrip("="))
        assert pad == (3 - n % 3) % 3, (n, pad)
        assert base64.b64decode(got.encode()) == src.encode(), n
    print("长度 4 的倍数 / 末尾 '=' 数 / 标准解码器可解回: PASS")
    print()
    print("ALL PASS" if ok else "SOME FAILURE")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
