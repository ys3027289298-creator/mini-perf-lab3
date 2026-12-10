# -*- coding: utf-8 -*-
"""p3_trim 验收基准；档位从 1000 逐档放大到 1,000,000。

两个被测量：
  trim()      去空白后的串本身
  trim_len()  编解码路径上要的「去完的长度」，不构造结果串

判据（需求第 2、3、8 条）：
  1000 字符档 trim() 单次 <= 1 us；
  1,000,000 字符档 trim() 单次 <= 1 ms；
  其余档按长度线性给出预算（1000:1us，1M:1ms，即 1 ns/字符），逐档都要达标。

计时取多次采样的中位值：WSL2 上单次墙钟会被调度抢占拉长，
最小值过于乐观、平均值又被离群值带偏；中位值对常态最稳，
同时把最小值与 p10 一并打印，便于看出是否有长尾分配（见 README）。
"""
import os
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "python"))
import perf3

SIZES = [1000, 2000, 5000, 10000, 20000, 50000, 100000, 200000,
         500000, 750000, 1_000_000]


def stats_us(fn, arg, repeat):
    for _ in range(min(50, repeat)):
        fn(arg)
    samples = []
    for _ in range(repeat):
        t0 = time.perf_counter()
        fn(arg)
        samples.append((time.perf_counter() - t0) * 1e6)
    samples.sort()
    return samples[0], samples[len(samples) // 10], samples[len(samples) // 2]


def main():
    print(f"{'n':>9} {'trim min':>9} {'p10':>8} {'median':>8} "
          f"{'len med':>8} {'budget':>8} {'result':>7}")
    all_ok = True
    for n in SIZES:
        s = " " + "x" * (n - 2) + " "
        repeat = 2000 if n <= 10000 else (200 if n <= 100000 else 60)
        lo, p10, med = stats_us(perf3.trim, s, repeat)
        _, _, len_med = stats_us(perf3.trim_len, s, repeat)

        correct = perf3.trim(s) == s.strip() and perf3.trim_len(s) == n - 2
        budget = n / 1000.0              # 1 ns/字符：1000 -> 1us，1M -> 1ms
        ok = correct and med <= budget
        all_ok = all_ok and ok
        print(f"{n:>9} {lo:>9.2f} {p10:>8.2f} {med:>8.2f} "
              f"{len_med:>8.2f} {budget:>8.2f} {'PASS' if ok else 'FAIL':>7}")

    # 三种内容形态在 1M 档都要达标：两端有空白、全空白、无空白
    print()
    print(f"{'1M shape':>10} {'trim min':>9} {'p10':>8} {'median':>8} {'result':>7}")
    n = 1_000_000
    shapes = [("padded", " " + "x" * (n - 2) + " "),
              ("ws only", " " * n),
              ("no ws", "x" * n)]
    for name, s in shapes:
        lo, p10, med = stats_us(perf3.trim, s, 60)
        ok = perf3.trim(s) == s.strip() and med <= 1000.0
        all_ok = all_ok and ok
        print(f"{name:>10} {lo:>9.2f} {p10:>8.2f} {med:>8.2f} "
              f"{'PASS' if ok else 'FAIL':>7}")

    print()
    print("ALL PASS" if all_ok else "SOME FAILURE")
    return 0 if all_ok else 1


if __name__ == "__main__":
    sys.exit(main())
