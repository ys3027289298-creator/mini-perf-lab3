# -*- coding: utf-8 -*-
"""globfast 性能仪表盘：星号数 1..5 的 C 热路径延迟曲线 + 题面门限场景。

完整硬门限验收见 `make acceptance`（tests/test_globfast.c +
bench/glob_acceptance.py，落 artifacts/glob_acceptance.json）。
本脚本只做快速、可读的多轮中位数展示。

用法：python3 -I bench/glob_bench.py
"""
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(os.path.dirname(HERE), "python"))
import perf3  # noqa: E402


def py_backtrack(s, p):
    def rec(i, j):
        n, m = len(s), len(p)
        if j == m:
            return i == n
        if p[j] == '*':
            return rec(i, j + 1) or (i < n and rec(i + 1, j))
        if i == n:
            return False
        return (p[j] == '?' or p[j] == s[i]) and rec(i + 1, j + 1)
    return rec(0, 0)


def best_py_us(s, p, iters):
    for _ in range(3):
        py_backtrack(s, p)
    best = float("inf")
    for _ in range(iters):
        t0 = time.perf_counter_ns()
        py_backtrack(s, p)
        best = min(best, time.perf_counter_ns() - t0)
    return best / 1000.0


def main():
    print("globfast dashboard —", perf3.glob_version())
    print("计时：C 侧为库内批量 50000 次/轮 × 15 轮的中位数（ns/次）\n")

    s_patho = "a" * 63 + "b"   # 64B，回溯病态输入
    s_simple = "b" * 64

    print("星号数曲线（模式 (*a)^k）")
    print(f"{'k':>2} {'C(patho)ns':>11} {'C(simple)ns':>12} "
          f"{'Py回溯 patho':>13} {'对Py加速':>10}")
    for k in range(1, 6):
        p = "*a" * k
        c1 = perf3.glob_bench_oneshot_ns(s_patho, p, calls=50000, rounds=15)["median_ns"]
        c2 = perf3.glob_bench_oneshot_ns(s_simple, p, calls=50000, rounds=15)["median_ns"]
        if k <= 3:
            py_us = best_py_us(s_patho, p, {1: 50, 2: 15, 3: 3}[k])
            speed = py_us * 1000 / c1
            print(f"{k:>2} {c1:>11.2f} {c2:>12.2f} {py_us:>11.2f}us {speed:>9.0f}x")
        else:
            print(f"{k:>2} {c1:>11.2f} {c2:>12.2f} {'(C验收含基线)':>13} {'':>10}")

    print("\n题面门限代表场景")
    route = "/api/users/" + "0" * 53
    cases = [
        ("C1 单星 路由 /api/users/*", route, "/api/users/*", 50),
        ("C1 单星 63字面尾 *+63b", s_simple, "*" + "b" * 63, 50),
        ("C1 单星 63个? *+63?", "a" * 64, "*" + "?" * 63, 50),
        ("C2 五星 (*a)^5", s_simple, "*a*a*a*a*a", 200),
        ("C2 五星 /*/*/*/*/*", "/a/b/c/d/e" + "x" * 54, "/*/*/*/*/*", 200),
        ("C2 五星 路由段", route, "/api/*/users/*/seg/*/x/*/y*", 200),
    ]
    worst1 = worst2 = 0.0
    for name, s, p, limit in cases:
        st = perf3.glob_bench_oneshot_ns(s, p, calls=50000, rounds=21)
        with perf3.GlobPattern(p) as g:
            sc = g.bench_ns(s, calls=50000, rounds=21)
        # 门限按编译服务路径口径；oneshot 含解析，仅展示参考。
        w = sc["median_ns"]
        wo = st["median_ns"]
        if limit == 50:
            worst1 = max(worst1, w)
        else:
            worst2 = max(worst2, w)
        print(f"  {name:32s} oneshot {wo:7.2f}  compiled {sc['median_ns']:7.2f}"
              f"  (门限 {limit}) [{'PASS' if w <= limit else 'FAIL'}]")
    print(f"\nC1 编译路径最差中位数 {worst1:.2f} ns <= 50  -> {'PASS' if worst1 <= 50 else 'FAIL'}")
    print(f"C2 编译路径最差中位数 {worst2:.2f} ns <= 200 -> {'PASS' if worst2 <= 200 else 'FAIL'}")
    return 0 if worst1 <= 50 and worst2 <= 200 else 1


if __name__ == "__main__":
    sys.exit(main())
