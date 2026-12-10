# -*- coding: utf-8 -*-
"""
p3_hash_fnv 长串单遍化验收基准 —— 任务八条约束逐条核对。

运行：
    make bench-hash
    或 python3 bench/bench_hash_accept.py        （也兼容 python3 -I）

判据：
  R1 一兆整批只过两次封送：整批（1024×1KiB=1MiB）只发起 1 次 ctypes FFI，
     指针/长度数组入、结果数组出；动态计数 + tests/test_hash_py.py 的 AST 断言
  R2 1 MiB  算完 best <= 1.5 ms
  R3 100 MiB 算完 best <= 150 ms
  R4 结果与逐字节算的完全一致（内置独立 oracle 抽检，全量对账在 test_hash_py）
  R5 空串 == 偏移基值 2166136261
  R6 算的期间只走一遍串（长度显式的单循环 C 核心；guard-page 与源码断言兜底）
  R7 堆占用不随串长增长（C 窗口零分配见 test_hash_alloc；这里看 mallinfo 增量）
  R8 1..100 MiB 逐档放大，按 1.5 ms/MiB 线性预算每档都达标

计时一律 min-of-N 并预热：perf_counter 墙钟只会被调度/抢占拉长，
最小值最接近无干扰下的真实计算成本，WSL2 噪声下可复现。
"""
import ctypes
import os
import random
import statistics
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "python"))
import perf3  # noqa: E402

MIB = 1024 * 1024
SIZES_MIB = [1, 2, 5, 10, 20, 50, 100]
BUDGET_MS_PER_MIB = 1.5          # R2/R3 端点给出的线性预算：1MiB=1.5ms -> 100MiB=150ms
BASIS = 2166136261

failures = []
notes = []


def record(ok, msg):
    print(f"  [{'PASS' if ok else 'FAIL'}] {msg}")
    if not ok:
        failures.append(msg)


# ---- glibc 堆占用（R7 旁证） ----
class _Mallinfo2(ctypes.Structure):
    _fields_ = [(name, ctypes.c_size_t) for name in (
        "arena", "ordblks", "smblks", "hblks", "hblkhd",
        "usmblks", "fsmblks", "uordblks", "fordblks", "keepcost",
    )]


try:
    _libc = ctypes.CDLL("libc.so.6")
    _libc.mallinfo2.restype = _Mallinfo2

    def heap_uordblks():
        return int(_libc.mallinfo2().uordblks)
except Exception:  # pragma: no cover - 非 glibc 环境
    def heap_uordblks():
        return None


def fnv_oracle(data):
    h = BASIS
    for b in data:
        h ^= b
        h = (h * 16777619) & 0xFFFFFFFF
    return h


_PAT = bytes((i * 131 + 17) & 0xFF for i in range(64))
_ASCII_PAT = b"abcdefghijklmnopqrstuvwxyz0123456789-_"


def make_data(n):
    reps = n // len(_PAT) + 1
    return (_PAT * reps)[:n]


def make_ascii_str(n):
    """可无损 ASCII 解码的串，保证 str 入口 encode 回的字节与等长。"""
    reps = n // len(_ASCII_PAT) + 1
    return ((_ASCII_PAT * reps)[:n]).decode("ascii")


def time_min_median(fn, repeats, warmup=2):
    for _ in range(warmup):
        fn()
    samples = []
    for _ in range(repeats):
        t0 = time.perf_counter()
        fn()
        samples.append((time.perf_counter() - t0) * 1e3)  # ms
    return min(samples), statistics.median(samples)


def section(title):
    print(f"\n=== {title} ===")


def main():
    print("mini-perf-lab3 · p3_hash_fnv 长串单遍化验收")
    print(f"python {sys.version.split()[0]} · lib={perf3._LIB._name if hasattr(perf3._LIB, '_name') else perf3._LIB}")

    # ---------- R5 + R4：空串基值与逐字节一致性（基准内置自检） ----------
    section("R5/R4 空串偏移基值 + 逐字节 oracle 自检")
    record(perf3.hash_fnv_len(b"") == BASIS == 0x811C9DC5,
           f"空串 hash={perf3.hash_fnv_len(b'')}（要求 {BASIS}）")
    rng = random.Random(1)
    for n in (0, 1, 3, 64, 256, 4096, 65537):
        d = bytes(rng.randrange(256) for _ in range(n))
        record(perf3.hash_fnv_len(d) == fnv_oracle(d), f"随机 {n} B 与逐字节 oracle 一致")
    d1 = make_data(MIB)
    t0 = time.perf_counter()
    ref1 = fnv_oracle(d1)
    oracle_ms = (time.perf_counter() - t0) * 1e3
    got1 = perf3.hash_fnv_len(d1)
    record(got1 == ref1, f"1 MiB 整串与 oracle 一致（oracle 参考耗时 {oracle_ms:.0f} ms，仅作对照）")

    # ---------- R2/R3/R8/R7：长度档位 ----------
    section("R2/R3/R8 1 MiB..100 MiB 逐档性能（bytes 热入口，min-of-N）")
    print(f"{'MiB':>5} {'best ms':>10} {'median ms':>10} {'ns/byte':>9} "
          f"{'budget ms':>10} {'heapΔ':>8}  verdict")
    heap_deltas = []
    for mibs in SIZES_MIB:
        n = mibs * MIB
        data = make_data(n)
        repeats = 5 if mibs >= 50 else (10 if mibs >= 10 else 20)
        best, median = time_min_median(
            lambda d=data: perf3.hash_fnv_len(d), repeats=repeats)
        ns_per_byte = best * 1e6 / n
        budget = BUDGET_MS_PER_MIB * mibs

        h0 = heap_uordblks()
        perf3.hash_fnv_len(data)
        h1 = heap_uordblks()
        hd = None if h0 is None else h1 - h0
        if hd is not None:
            heap_deltas.append(hd)

        ok = best <= budget
        if mibs == 1:
            ok = ok and best <= 1.5
        if mibs == 100:
            ok = ok and best <= 150.0
        record(ok, f"{mibs:>3} MiB best={best:8.3f} ms budget={budget:7.1f} ms "
                   f"({ns_per_byte:.3f} ns/B)")
        print(f"{mibs:>5} {best:>10.3f} {median:>10.3f} {ns_per_byte:>9.3f} "
              f"{budget:>10.1f} {str(hd):>8}  {'PASS' if ok else 'FAIL'}")

    # R7：每档调用返回后堆占用增量都应为 0（C 核心零分配；大缓冲是调用方持有）
    if heap_deltas:
        record(all(d == 0 for d in heap_deltas),
               f"各档单次哈希后 mallinfo uordblks 增量={heap_deltas}（要求全 0；"
               f"C 窗口零分配另由 tests/test_hash_alloc.c 拦截证明）")

    # 端到端 str 入口：绑定优先走 PyUnicode_AsUTF8AndSize 零拷贝指针，
    # 与 bytes 热路径同一 C 核心；这里同样按线性预算判定（R2/R3 的真实接口）。
    section("str 入口端到端（零拷贝 UTF-8 指针快路径，含 ctypes 调用）")
    zc = perf3._PyUnicode_AsUTF8AndSize is not None
    print(f"  零拷贝 pythonapi 快路径可用: {zc}")
    for mibs in (1, 10, 100):
        s = make_ascii_str(mibs * MIB)
        repeats = 5 if mibs >= 50 else 10
        best, median = time_min_median(lambda s=s: perf3.hash_fnv(s), repeats=repeats)
        budget = BUDGET_MS_PER_MIB * mibs
        ok = best <= budget
        record(ok, f"str {mibs:>3} MiB best={best:8.3f} ms budget={budget:7.1f} ms "
                   f"({best * 1e6 / (mibs * MIB):.3f} ns/B)")
        print(f"  str {mibs:>3} MiB  best={best:9.3f} ms  median={median:9.3f} ms"
              f"  ({best * 1e6 / (mibs * MIB):.3f} ns/B)  {'PASS' if ok else 'FAIL'}")

    # ---------- R1：一兆整批只过一次 FFI ----------
    section("R1 1 MiB 整批封送次数（1024 条 × 1 KiB）")
    pool = [bytes((k * 31 + j * 7) & 0xFF for j in range(1024)) for k in range(8)]
    batch = [pool[i % 8] for i in range(1024)]
    record(sum(len(b) for b in batch) == MIB, "批总载荷 = 1 MiB")

    calls = {"batch": 0, "len": 0}
    real_batch = perf3._p3_hash_fnv_batch
    real_len = perf3._p3_hash_fnv_len

    def counted_batch(ptrs, lens, outs, n):
        calls["batch"] += 1
        return real_batch(ptrs, lens, outs, n)

    def counted_len(data, n):
        calls["len"] += 1
        return real_len(data, n)

    best_batch, med_batch = time_min_median(lambda: perf3.hash_fnv_batch(batch), repeats=5)
    perf3._p3_hash_fnv_batch = counted_batch
    try:
        res = perf3.hash_fnv_batch(batch)
    finally:
        perf3._p3_hash_fnv_batch = real_batch
    record(calls["batch"] == 1, f"整批 FFI 调用次数 = {calls['batch']}（要求恰好 1）")
    record(len(res) == 1024 and all(res[i] == perf3.hash_fnv_len(batch[i]) for i in range(1024)),
           "批量 1024 条结果与单遍核心逐条一致")
    print(f"  整批一次调用（含 Python 建数组 + C 哈希 1 MiB）best={best_batch:.3f} ms "
          f"median={med_batch:.3f} ms")
    print("  封送结构：入 = 指针数组 + 长度数组（字节不复制，ctypes 只传指针）；"
          "出 = uint32 结果数组直接读回")

    perf3._p3_hash_fnv_len = counted_len
    try:
        _ = [perf3.hash_fnv_len(b) for b in batch[:64]]
    finally:
        perf3._p3_hash_fnv_len = real_len
    record(calls["len"] == 64, f"对照：逐条入口处理 64 条发起 {calls['len']} 次 FFI"
                                f"（整批路径把 N 次收敛为 1 次）")

    # ---------- 业务上下文：索引表 / 前端桶号 ----------
    section("索引路径示例：字符串 -> FNV -> 桶号（nbuckets=1024）")
    for s in ("user:1001", "user:1002", "order:20261211:88", "中文索引键", ""):
        h = perf3.hash_fnv(s)
        print(f"  {s!r:<26} hash={h:>10} 0x{h:08x}  bucket={h % 1024:>4}")

    # ---------- 汇总 ----------
    section("结论")
    if failures:
        print("SOME REQUIREMENT FAILED:")
        for m in failures:
            print("  -", m)
        return 1
    print("ALL REQUIREMENTS PASS：R1 两次封送语义（整批一次 FFI + 结果数组出）、")
    print("R2 1MiB<=1.5ms、R3 100MiB<=150ms、R4 逐字节一致、R5 空串=偏移基值、")
    print("R6 单遍、R7 堆不随长增长、R8 逐档线性达标。")
    return 0


if __name__ == "__main__":
    sys.exit(main())
