# -*- coding: utf-8 -*-
"""p3_is_alpha 的 Python/ctypes 验收：题面五条语义、字节穷举、随机 fuzz。

直接通过仓库的公开绑定 python/perf3.py 调用 C 内核；
运行前需先 `make`（生成 build/plain/libperf3.so）。
"""
import os
import random
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "python"))

import perf3  # noqa: E402

fails = []
checks = 0


def check(cond, label):
    global checks
    checks += 1
    if not cond:
        fails.append(label)
        print("FAIL:", label)


def py_oracle(s):
    """严格 ASCII 字母 oracle（按 Unicode 码点；非 A-Z/a-z 一律 False）。"""
    return len(s) > 0 and all(("A" <= c <= "Z") or ("a" <= c <= "z") for c in s)


# ---- 题面点名的五样（走公开 Python 入口，含 utf-8 编码与 ctypes 封送） ----
check(perf3.is_alpha("abc1def") is False, "含数字 'abc1def' 必须返回不是")
check(perf3.is_alpha("abcédef") is False, "含一个两字节 UTF-8 字符 é(C3 A9) 必须返回不是")
check(perf3.is_alpha("abcĀdef") is False, "含两字节字符 Ā(C4 80) 必须返回不是")
check(perf3.is_alpha("abc(def)") is False, "含圆括号 'abc(def)' 必须返回不是")
check(perf3.is_alpha("abcdefghijklmnopqrstuvwxyz") is True, "全小写字母必须返回是")
check(perf3.is_alpha("ABCDEFGHIJKLMNOPQRSTUVWXYZ") is True, "全大写字母必须返回是")
check(perf3.is_alpha("AbC") is True, "大小写混合必须返回是")
check(perf3.is_alpha("") is False, "空串必须返回不是")
# 采样里的边界形态
check(perf3.is_alpha("a1") is False and perf3.is_alpha("1") is False, "数字在首/单独必须返回不是")
check(perf3.is_alpha("é") is False and perf3.is_alpha("中") is False, "单独多字节字符必须返回不是")
check(perf3.is_alpha("(") is False and perf3.is_alpha(")") is False, "单独圆括号必须返回不是")

# ---- C 内核字节级穷举：单字节 1..255 嵌入 a<c>z ----
lib = perf3._LIB  # perf3 导入时已设置 p3_is_alpha 的 argtypes/restype
for c in range(1, 256):
    buf = b"a" + bytes([c]) + b"z"
    got = bool(lib.p3_is_alpha(buf))
    want = py_oracle(buf.decode("latin-1"))
    check(got == want, f"单字节 0x{c:02X}: got {got} want {want}")

# ---- 全部双字节组合（1..255），直接打 C 内核 ----
pair_mismatch = 0
for b1 in range(1, 256):
    for b2 in range(1, 256):
        buf = b"a" + bytes([b1, b2]) + b"z"
        got = bool(lib.p3_is_alpha(buf))
        want = all((65 <= b <= 90) or (97 <= b <= 122) for b in buf)
        if got != want:
            pair_mismatch += 1
            if pair_mismatch <= 5:
                print(f"FAIL pair {b1:02X} {b2:02X}: got {got} want {want}")
check(pair_mismatch == 0, f"65025 组双字节组合全部与 oracle 一致（不一致 {pair_mismatch}）")
checks += 1

# ---- 公开入口随机 fuzz：ASCII 混合 + Unicode 多字节 ----
rnd = random.Random(20261212)
alpha = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"
weird = "0123456789()[]{} ,.;:!-_/\\\t\n" + "éĀ中文字符ＡＢＣ"
for t in range(20000):
    n = rnd.randrange(0, 80)
    alphabet = alpha + weird
    s = "".join(rnd.choice(alphabet) for _ in range(n))
    got = perf3.is_alpha(s)
    want = py_oracle(s)
    check(got is want, f"fuzz str #{t} len={n}: {s!r} got {got} want {want}")
checks += 1

# ---- 一万字符档位的正确性（性能数字由 bench/bench_is_alpha.py 统计） ----
big = "a" * 10000
check(perf3.is_alpha(big) is True, "一万个全小写字母返回是")
check(perf3.is_alpha("a" * 5000 + "1" + "a" * 4999) is False, "一万字符中间含数字返回不是")
check(perf3.is_alpha("a" * 9998 + "é") is False, "一万字符尾部含两字节字符返回不是")
check(perf3.is_alpha("(" + "a" * 9999) is False, "一万字符开头含圆括号返回不是")

# ---- 公开入口单次耗时的信息性测量（不是门禁；预算见 bench 聚合） ----
import time  # noqa: E402
N = 2000
t0 = time.perf_counter_ns()
for _ in range(N):
    perf3.is_alpha(big)
dt_pub_ns = (time.perf_counter_ns() - t0) / N
raw = big.encode("utf-8")
t0 = time.perf_counter_ns()
for _ in range(N):
    lib.p3_is_alpha(raw)
dt_kernel_ns = (time.perf_counter_ns() - t0) / N
print(f"info: 10000 chars public ctypes entry median-of-batch = {dt_pub_ns:.1f} ns/call "
      f"(encode+marshal included); raw kernel batch avg = {dt_kernel_ns:.1f} ns/call")

if fails:
    print(f"PYTHON IS_ALPHA TESTS FAILED: {len(fails)} failures / {checks} check groups")
    sys.exit(1)
print(f"ALL python/test_is_alpha_py.py CHECKS PASSED "
      f"(required vectors + 255 single bytes + 65025 pairs + 20000 fuzz + 10k cases)")
