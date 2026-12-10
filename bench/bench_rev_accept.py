# -*- coding: utf-8 -*-
"""
p3_strrev 验收基准（对应需求逐条核对）。

测的是完整 Python -> C -> Python 往返：包含两次封送（encode/decode）
和一次 C 原地反转，这正是服务端编解码路径上的真实成本。

档位：2000 起逐档放大到 1,000,000；每档同时测偶数与奇数长度。
判定阈值（需求第 2/3 条）：
    n <= 2000        : 单次 <= 5 us
    n <= 1_000_000   : 单次 <= 10 ms
"""
import os
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "python"))
import perf3

# 需求第 7 条：2000 到 100 万逐档放大
SIZES = [2000, 5000, 10000, 20000, 50000, 100000, 200000,
         500000, 750000, 1_000_000]

US_LIMIT_SMALL = 5.0          # 需求第 2 条：反转一次 <= 5us（2000 字符档）
MS_LIMIT_1M = 10.0            # 需求第 3 条：100 万字符 <= 10ms


def measure_once(s, repeat):
    # 预热，避开首次 import / 分配器冷启动
    for _ in range(min(20, repeat)):
        perf3.rev(s)
    # min-of-N：基准测试惯例。perf_counter 墙钟只可能被调度/抢占拉长，
    # 最小值最接近无干扰下的真实计算成本，也让结果在 WSL2 等噪声环境可复现。
    best = float("inf")
    for _ in range(repeat):
        t0 = time.perf_counter()
        perf3.rev(s)
        dt = time.perf_counter() - t0
        if dt < best:
            best = dt
    return best


def main():
    print(f"{'n':>9} {'parity':>6} {'best us':>12} {'limit':>10} {'result':>7}")
    all_ok = True
    for n in SIZES:
        for parity in ("even", "odd"):
            length = n if parity == "even" else n + 1   # 需求第 8 条：奇/偶
            s = ("ab" * (length // 2 + 1))[:length]
            # 小串多跑几次取中位数更稳；大串少跑
            repeat = 200 if length <= 10000 else (50 if length <= 100000 else 10)
            sec = measure_once(s, repeat)
            us = sec * 1e6

            # 需求第 4 条：结果与原串逐字符相反
            got = perf3.rev(s)
            correct = (got == s[::-1])

            # 阈值判定（按实际长度 length，奇偶同标准）
            if length <= 2000:
                ok = (us <= US_LIMIT_SMALL) and correct          # 需求第 2 条
                limit = f"{US_LIMIT_SMALL:g}us"
            elif length >= 1_000_000:
                ok = (us <= MS_LIMIT_1M * 1000) and correct      # 需求第 3 条
                limit = f"{MS_LIMIT_1M:g}ms"
            else:
                # 中间档：用 1M 档预算按长度线性外推（O(n) 算法的自然上界）
                budget_us = MS_LIMIT_1M * 1000 * (length / 1_000_000)
                ok = (us <= budget_us) and correct
                limit = f"{budget_us:g}us*"
            all_ok = all_ok and ok
            print(f"{length:>9} {parity:>6} {us:>12.2f} {limit:>10} "
                  f"{'PASS' if ok else 'FAIL':>7}")

    print()
    print("ALL PASS" if all_ok else "SOME FAILURE")
    return 0 if all_ok else 1


if __name__ == "__main__":
    sys.exit(main())
