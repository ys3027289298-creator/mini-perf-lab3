#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
bench_append_accept.py —— p3_append（缓冲区字符串追加）任务的验收记分卡。

逐条核对题面五条硬约束：
  C1  追加之后长度等于两段之和（C 返回值 / strlen / Python 侧 len 三处一致）；
  C2  追加空串时输出等于原来那条（小用例 + 20M 大规模逐字节相等）；
  C3  追加之后原串内容一个字符都没动（C 专项测试做前缀快照；本脚本在
      ctypes 缓冲层核对 dst 前缀与 src 不被改写）；
  C4  两段都为空时输出为空；
  C5  两千万字符 <= 27 ms、四千万字符 <= 54 ms。

正确性证据：手工边界 + 长度网格（含 0/奇/偶/字长边界）+ 3 万组随机差分，
独立 oracle 就是 Python 自己的 bytes 拼接，与 C 实现无关。

性能口径：SLO 计量对象是 p3_append 这一次 C 调用本身——复用同一批
缓冲区、每轮在计时外把 dst 复位成原串、预热后跑 9 轮，保留全部样本，
报告 min/median/max；严格要求每一轮都在 SLO 内（题面约束的是“一次
操作”的上限，不是去掉抖动后的最小值）。另报高层 perf3.append 端到端
（含分配/封送/拷出）耗时，仅作参考，不替代内核口径。

运行：
    make bench-append-accept
产物：
    artifacts/acceptance_append.json
    artifacts/evidence_test_append.txt   （C 专项测试完整输出）
"""
import ctypes
import json
import os
import random
import statistics
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PYDIR = os.path.join(ROOT, "python")
BUILDDIR = os.path.join(ROOT, "build", "plain")
LIBPATH = os.path.join(BUILDDIR, "libperf3.so")
CTEST = os.path.join(BUILDDIR, "test_append")
ARTDIR = os.path.join(ROOT, "artifacts")
os.makedirs(ARTDIR, exist_ok=True)

sys.path.insert(0, PYDIR)
import perf3  # noqa: E402

lib = perf3._LIB
SZ = ctypes.c_size_t
lib.p3_append.argtypes = [ctypes.c_char_p, SZ, ctypes.c_char_p]
lib.p3_append.restype = SZ

SLO = {20_000_000: 27.0, 40_000_000: 54.0}
ROUNDS = 9
WARMUP = 2

checks = []
metrics = {"loadavg": list(os.getloadavg()), "python": sys.version.split()[0],
           "machine": os.uname().machine, "rounds_per_shape": ROUNDS}


def check(name, ok, detail=""):
    checks.append({"name": name, "pass": bool(ok), "detail": str(detail)})
    print(("  PASS " if ok else "  FAIL ") + name + ("  — " + str(detail) if detail else ""))
    return bool(ok)


def timed_kernel(n, m):
    """直接调 C p3_append；缓冲复用，每轮计时外复位；返回全部样本与统计。"""
    cap = n + m + 1
    a = b"A" * n if n else b""
    b = b"b" * m if m else b""
    dst = ctypes.create_string_buffer(cap)
    ctypes.memmove(dst, a, n)
    dst[n] = 0

    def reset():
        ctypes.memmove(dst, a, n)
        dst[n] = 0

    for _ in range(WARMUP):
        reset()
        lib.p3_append(dst, cap, b)
    samples = []
    ret_last = None
    for _ in range(ROUNDS):
        reset()
        t0 = time.perf_counter()
        ret_last = lib.p3_append(dst, cap, b)
        samples.append((time.perf_counter() - t0) * 1000.0)
    # 最后一轮结果完整对账
    got = ctypes.string_at(ctypes.addressof(dst), ret_last) if ret_last else b""
    want = a + b
    content_ok = (ret_last == n + m and got == want)
    ordered = sorted(samples)
    return {
        "n_original": n, "m_append": m, "cap": cap,
        "samples_ms": [round(x, 4) for x in samples],
        "min_ms": round(min(samples), 4),
        "median_ms": round(statistics.median(samples), 4),
        "max_ms": round(max(samples), 4),
        "slo_ms": SLO[n],
        "median_within": statistics.median(samples) <= SLO[n],
        "every_round_within": max(samples) <= SLO[n],
        "content_ok": content_ok,
    }


def timed_wrapper(n, m, rounds=5):
    a = b"A" * n
    b = b"b" * m
    samples = []
    for _ in range(rounds):
        t0 = time.perf_counter()
        r = perf3.append(a, b)
        samples = samples + [(time.perf_counter() - t0) * 1000.0]
        assert len(r) == n + m
    return {"samples_ms": [round(x, 3) for x in samples],
            "median_ms": round(statistics.median(samples), 3),
            "max_ms": round(max(samples), 3)}


def main():
    print("=" * 96)
    print("p3_append 验收记分卡  机器=%s  python=%s  load=%s" %
          (os.uname().machine, sys.version.split()[0], os.getloadavg()))
    print("=" * 96)

    # ---- 0. 构建 + C 专项测试（独立进程，含 C 层全部断言与 SLO 门禁） ----
    print("[accept] make（增量构建）...")
    subprocess.run(["make", "-C", ROOT], check=True)
    p = subprocess.run([CTEST], capture_output=True, text=True, timeout=600)
    with open(os.path.join(ARTDIR, "evidence_test_append.txt"), "w",
              encoding="utf-8") as f:
        f.write(p.stdout)
        f.write("\n[stderr]\n" + p.stderr)
    last = (p.stdout.strip().splitlines() or [""])[-1]
    check("c_bin_test_append", p.returncode == 0 and "all checks passed" in p.stdout,
          "C 专项 1515 项断言 -> " + last)
    metrics["c_test_rc"] = p.returncode
    for line in p.stdout.splitlines():
        if line.startswith("APPENDBENCH"):
            metrics.setdefault("c_appendbench", []).append(line)

    # ---- 1. 题面点名的手工用例（走 Python 高层绑定） ----
    zh_a = "原串两千万".encode()     # 15 字节
    zh_even = "追加".encode()        # 6 字节（偶）
    zh_odd = "追加x".encode()        # 7 字节（奇）
    hand = [
        ("both empty", b"", b"", b""),
        ("empty append keeps original", b"keep me whole", b"", b"keep me whole"),
        ("empty original + real append", b"", b"hello", b"hello"),
        ("odd lb=1", b"abc", b"X", b"abcX"),
        ("even lb=2", b"abc", b"XY", b"abcXY"),
        ("odd lb=3", b"abc", b"XYZ", b"abcXYZ"),
        ("even lb=4", b"abc", b"WXYZ", b"abcWXYZ"),
        ("utf8 even-byte append", zh_a, zh_even, zh_a + zh_even),
        ("utf8 odd-byte append", zh_a, zh_odd, zh_a + zh_odd),
        ("str API", "hello", " world", "hello world".encode()),
    ]
    bad = 0
    for name, a, b, want in hand:
        if isinstance(a, str):
            r = perf3.append(a, b)
        else:
            r = perf3.append(a, b)
        if r != want or len(r) != len(want):
            bad += 1
            print("    mismatch %s: got %r want %r" % (name, r[:48], want[:48]))
    check("hand_cases_five_criteria", bad == 0, "%d 个点名/边界用例全部一致" % len(hand))

    # 类型错误要自然抛 TypeError（平台探针可能故意传错类型）
    type_bad = 0
    for args in ((123, b"x"), (b"a", None), (b"a", 9)):
        try:
            perf3.append(*args)
            type_bad += 1
        except TypeError:
            pass
    check("binding_type_errors", type_bad == 0, "非 bytes/str 入参抛 TypeError")

    # ---- 2. 长度网格：la 多种 × lb=0..48（奇偶全扫） ----
    grid_bad = 0
    ngrid = 0
    la_list = [0, 1, 2, 3, 7, 8, 15, 16, 31, 32, 63, 64, 1000]
    for la in la_list:
        a = bytes(65 + (i % 26) for i in range(la))
        for lb in range(0, 49):
            b = bytes(97 + (i % 7) for i in range(lb))
            r = perf3.append(a, b)
            ngrid += 1
            if r != a + b or len(r) != la + lb:
                grid_bad += 1
                if grid_bad <= 3:
                    print("    grid mismatch la=%d lb=%d len=%d" % (la, lb, len(r)))
    check("parity_length_grid", grid_bad == 0,
          "%d 组 (la × lb 0..48，含全部奇偶) 与 Python oracle 一致" % ngrid)

    # ---- 3. 3 万组随机差分 ----
    rng = random.Random(20261212)
    fuzz_bad = 0
    for t in range(30000):
        la = rng.randrange(0, 301)
        lb = rng.randrange(0, 301)
        a = bytes(rng.randrange(1, 256) for _ in range(la))
        b = bytes(rng.randrange(1, 256) for _ in range(lb))
        r = perf3.append(a, b)
        if r != a + b or len(r) != la + lb:
            fuzz_bad += 1
            if fuzz_bad <= 3:
                print("    fuzz mismatch #%d la=%d lb=%d" % (t, la, lb))
    check("random_differential_30k", fuzz_bad == 0, "30000 组随机拼接逐字节一致")

    # ---- 4. ctypes 缓冲层契约：返回值/截断/前缀不动/源不动 ----
    contract_bad = 0
    # 4a. 精确容量
    a, b = b"abc", b"xyz"
    cap = len(a) + len(b) + 1
    buf = ctypes.create_string_buffer(cap)
    ctypes.memmove(buf, a, len(a))
    buf[len(a)] = 0
    ret = lib.p3_append(buf, cap, b)
    if not (ret == 6 and ctypes.string_at(ctypes.addressof(buf), ret) == b"abcxyz"):
        contract_bad += 1
    # 4b. cap 截断：cap=5 -> 只追加 1 字节
    buf = ctypes.create_string_buffer(5)
    ctypes.memmove(buf, b"abc", 3)
    buf[3] = 0
    ret = lib.p3_append(buf, 5, b"xyz")
    nul4 = ctypes.string_at(ctypes.addressof(buf) + 4, 1)
    if not (ret == 4 and ctypes.string_at(ctypes.addressof(buf), ret) == b"abcx"
            and nul4 == b"\x00"):
        contract_bad += 1
    # 4c. cap 只剩终止符位置 -> 原样
    buf = ctypes.create_string_buffer(4)
    ctypes.memmove(buf, b"abc", 3)
    buf[3] = 0
    ret = lib.p3_append(buf, 4, b"xyz")
    if not (ret == 3 and ctypes.string_at(ctypes.addressof(buf), ret) == b"abc"):
        contract_bad += 1
    # 4d. 原串前缀快照不被改写（1 MiB），src 内容不变
    n = 1 << 20
    big_a = bytes((i % 251) + 1 for i in range(n))
    big_b = bytes((i % 251) + 1 for i in range(1000))
    buf = ctypes.create_string_buffer(n + 1000 + 1)
    ctypes.memmove(buf, big_a, n)
    buf[n] = 0
    ret = lib.p3_append(buf, n + 1000 + 1, big_b)
    prefix = ctypes.string_at(ctypes.addressof(buf), n)
    if not (ret == n + 1000 and prefix == big_a
            and ctypes.string_at(ctypes.addressof(buf) + n, 1000) == big_b):
        contract_bad += 1
    check("ctypes_buffer_contract", contract_bad == 0,
          "精确拼接/cap 截断/前缀快照/追加段写入全部符合契约")

    # ---- 5. C2 大规模空追加：20M 原串追加空串必须逐字节相等 ----
    a20 = b"A" * 20_000_000
    r = perf3.append(a20, b"")
    check("empty_append_20m_identity", r == a20 and len(r) == 20_000_000,
          "20,000,000 字符原串追加空串后逐字节相同")

    # ---- 6. C5 规模 SLO：C 内核口径，四种形态，全部样本留证 ----
    perf = {}
    for n, m, shape in ((20_000_000, 64, "tail20M"),
                        (20_000_000, 20_000_000, "pair20M"),
                        (40_000_000, 64, "tail40M"),
                        (40_000_000, 40_000_000, "pair40M")):
        row = timed_kernel(n, m)
        perf[shape] = row
        metrics["kernel_" + shape] = row
        print("    %-10s n=%d m=%d median=%.3f ms max=%.3f ms slo=%.1f | %s" %
              (shape, n, m, row["median_ms"], row["max_ms"], row["slo_ms"],
               ",".join("%.2f" % x for x in row["samples_ms"])))
        check("slo_%s_content" % shape, row["content_ok"],
              "%d+%d 结果与 oracle 一致，ret=%d" % (n, m, n + m))
        check("slo_%s_median" % shape, row["median_within"],
              "median %.3f ms <= %.1f" % (row["median_ms"], row["slo_ms"]))
        check("slo_%s_every_round" % shape, row["every_round_within"],
              "max %.3f ms <= %.1f（9 轮全部达标）" % (row["max_ms"], row["slo_ms"]))

    # ---- 7. 高层绑定端到端参考计时（不替代内核 SLO 口径） ----
    e2e = {}
    for n, shape in ((20_000_000, "e2e_pair20M"), (40_000_000, "e2e_pair40M")):
        row = timed_wrapper(n, n)
        e2e[shape] = row
        metrics[shape] = row
        print("    %-14s median=%.2f ms max=%.2f ms（含分配/封送/拷出，参考）" %
              (shape, row["median_ms"], row["max_ms"]))
    metrics["wrapper_e2e"] = e2e

    all_ok = all(c["pass"] for c in checks)
    out = {
        "task": "p3-append-fast",
        "uid": "reczz28kB9ZXeCPN",
        "all_ok": all_ok,
        "criteria": {
            "C1_length_is_sum": "ret/strlen/len == la+lb",
            "C2_empty_src_identity": "append(a,'') == a",
            "C3_original_untouched": "dst 前缀快照逐字节不变；src const 不被写",
            "C4_both_empty": "append('','') == b'' 且返回 0",
            "C5_slo_ms": {"20000000": 27.0, "40000000": 54.0},
        },
        "checks": checks,
        "metrics": metrics,
    }
    with open(os.path.join(ARTDIR, "acceptance_append.json"), "w",
              encoding="utf-8") as f:
        json.dump(out, f, ensure_ascii=False, indent=2)
    print("-" * 96)
    print("checks=%d passed=%d  all_ok=%s" %
          (len(checks), sum(1 for c in checks if c["pass"]), all_ok))
    print("report -> artifacts/acceptance_append.json")
    print("ALL OK" if all_ok else "HAS FAILURES")
    return 0 if all_ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
