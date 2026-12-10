# -*- coding: utf-8 -*-
"""bench_tokx.py —— tokx Python/ctypes 绑定层基准与正确性冒烟。

C 内核闸门（400ns / 800us / 20x）在 tests/bench_tokx.c 里用同一负载、
min-of-N 口径判定（`./build/plain/bench_tokx --gate`）。本脚本测量
**经过 ctypes 绑定后的完整 Python 入口**开销，并与纯 Python 逐字符参考
实现对照，覆盖服务端真实调用形态。

运行：`python3 -I bench/bench_tokx.py`（先 make）。
"""
import os
import sys
import time

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.abspath(os.path.join(_HERE, "..", "python")))

import tokx  # noqa: E402


def now():
    return time.perf_counter()


def min_ns(fn, samples=200, warmup=20):
    for _ in range(warmup):
        fn()
    best = float("inf")
    for _ in range(samples):
        t0 = now()
        fn()
        dt = (now() - t0) * 1e9
        if dt < best:
            best = dt
    return best


def min_us(fn, samples=50, warmup=5):
    for _ in range(warmup):
        fn()
    best = float("inf")
    for _ in range(samples):
        t0 = now()
        fn()
        dt = (now() - t0) * 1e6
        if dt < best:
            best = dt
    return best


def make_3600(dset, nd):
    """与 tests/bench_tokx.c 同构的 3600 字节负载（dset 为 nd 个分隔字节）。"""
    buf = bytearray()
    i = 0
    di = 0
    while len(buf) < 3600:
        buf += ("w%06d" % i).encode("ascii")  # 7 字节/词
        i += 1
        if len(buf) < 3600:
            buf.append(dset[di % nd])
            di += 1
    return bytes(buf)


def make_500k():
    return (" ".join("w%06d" % i for i in range(500000))).encode("utf-8")


def main():
    print("tokx Python 绑定基准（native impl=%s）" % tokx.native_impl().decode())

    s2 = make_3600(b", ", 2)
    s8 = make_3600(b",;| \t\n\r:", 8)
    assert len(s2) == 3600 and len(s8) == 3600, (len(s2), len(s8))
    w2 = tokx.tokenize_ref_bytes(s2, b", ")
    w8 = tokx.tokenize_ref_bytes(s8, b",;| \t\n\r:")
    assert tokx.tokenize_bytes(s2, b", ") == w2
    assert tokx.tokenize_bytes(s8, b",;| \t\n\r:") == w8
    print("负载: 3600/d2 词数=%d；3600/d8 词数=%d；正确性对拍通过" % (len(w2), len(w8)))

    # 绑定层 cut_index（含 ctypes 数组分配 + 整块读回 + unpack）
    idx2 = min_ns(lambda: tokx.cut_index(s2, b", "), samples=300)
    idx8 = min_ns(lambda: tokx.cut_index(s8, b",;| \t\n\r:"), samples=300)
    cnt2 = min_ns(lambda: tokx.count_words(s2, b", "), samples=300)
    print("PY_ROW cut_index 3600/d2 绑定层 min=%.1f ns/次" % idx2)
    print("PY_ROW cut_index 3600/d8 绑定层 min=%.1f ns/次" % idx8)
    print("PY_ROW count_words 3600/d2 绑定层 min=%.1f ns/次" % cnt2)

    # 完整 tokenize：一次 blob 调用 + 整块读回 + 解析 + 450 个 bytes->str 解码
    tok2 = min_us(lambda: tokx.tokenize(s2, ","), samples=100)
    tok8 = min_us(lambda: tokx.tokenize(s8, ",;| \t\n\r:"), samples=100)
    print("PY_ROW tokenize->list[str] 3600/d2 端到端 min=%.3f us/次（含 %d 个 Python 词对象）"
          % (tok2, len(w2)))
    print("PY_ROW tokenize->list[str] 3600/d8 端到端 min=%.3f us/次" % tok8)

    # 纯 Python 逐字符参考（服务端若不用 C 时的基线形态）
    ref8 = min_us(lambda: tokx.tokenize_ref_bytes(s8, b",;| \t\n\r:"), samples=30)
    print("PY_ROW 纯 Python 逐字符参考 3600/d8 min=%.1f us/次；C 绑定 tokenize_bytes 加速约 %.1fx"
          % (ref8, ref8 / (min_us(lambda: tokx.tokenize_bytes(s8, b",;| \t\n\r:"), samples=50))))

    # 50 万词：绑定层索引/计数（不物化 50 万个 str）
    big = make_500k()
    print("负载: 500k 词 L=%.2f MB" % (len(big) / 1e6))
    idx500 = min_us(lambda: tokx.cut_index(big, b" "), samples=10)
    cnt500 = min_us(lambda: tokx.count_words(big, b" "), samples=10)
    print("PY_ROW cut_index 500k 绑定层 min=%.1f us/次（C 内核闸门见 bench_tokx）" % idx500)
    print("PY_ROW count_words 500k 绑定层 min=%.1f us/次" % cnt500)
    assert len(tokx.cut_index(big, b" ")) == 500000
    assert tokx.count_words(big, b" ") == 500000

    print("bench_tokx.py OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
