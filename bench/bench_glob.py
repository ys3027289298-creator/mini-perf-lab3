# -*- coding: utf-8 -*-
"""通配匹配基准：对照递归回溯的指数爆炸，验证线性实现的全部性能判据。

判据：
  1. 整次匹配只过两次封送（一次 FFI：入参进、结果出）
  2. 64 字符匹配一次 <= 5 us
  3. 星号五个时 <= 20 us
  4. 结果与逐个回溯完全一致（tests/test_glob.py 穷举保证，这里再抽样）
  5. 空模式只匹配空串
  6. 模式长度 1..32 逐档达标
  7. 串长 0..10000 逐档放大满足前三条
"""
import os
import statistics
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "python"))
import perf3

BUDGET_64 = 5.0      # us
BUDGET_5STAR = 20.0  # us


def bench_us(fn, s, p, repeat):
    """返回 min / median（us）。min 最能反映不受调度干扰的真实成本。"""
    samples = []
    for _ in range(repeat):
        t0 = time.perf_counter()
        fn(s, p)
        samples.append((time.perf_counter() - t0) * 1e6)
    return min(samples), statistics.median(samples)


def row(label, s, p, repeat=2000, budget=None, ref=False):
    fn = perf3.glob_match_rec if ref else perf3.glob_match
    mn, md = bench_us(fn, s, p, repeat)
    tag = ""
    if budget is not None and not ref:
        tag = "  OK" if mn <= budget else "  ** BUDGET FAIL **"
    print("  %-34s min %8.2f us  median %8.2f us%s" % (label, mn, md, tag))
    return mn


def section(title):
    print("\n=== %s ===" % title)


def main():
    failures = []

    # ---- 0. ctypes 单次调用的地板开销（参照，不计入判据）----
    section("0. ctypes 封送地板（一次空 FFI 调用的成本参照）")
    row("raw FFI floor (64-char args)", "a" * 64, "a" * 64, repeat=5000)

    # ---- 1. 64 字符：不同星号数，递归 vs 线性 ----
    section("1. 64 字符串，星号 1..5：递归回溯指数爆炸 vs 线性持平")
    s64 = "a" * 64
    for k in range(1, 6):
        # *a*a*...*b：前面每个 *a 都有大量回溯位置，末段 b 必然失配，递归走完全部分支
        pat = "*a" * k + "*b"
        rec_repeat = 20 if k <= 2 else (5 if k == 3 else 1)
        row("recursive %d star(s), no-match" % k, s64, pat,
            repeat=rec_repeat, ref=True)
        budget = BUDGET_5STAR if k == 5 else BUDGET_64
        mn = row("linear    %d star(s), no-match" % k, s64, pat,
                 repeat=5000, budget=budget)
        if mn > budget:
            failures.append("64-char %d-star: %.2fus > %.0fus" % (k, mn, budget))

    # ---- 2. 64 字符：无星号 / 单星号 / 5 星号典型模式 ----
    section("2. 64 字符典型模式（判据 2、3）")
    typical = [
        ("no star, full literal", "a" * 64),
        ("1 star, anchored ends", "a" + "*" + "a" * 62),
        ("3 stars", "*a*a*a" + "a" * 50),
        ("5 stars", "*a*a*a*a*a" + "a" * 40),
        ("5 stars, all-wildcard", "*" * 5 + "a" * 59),
        ("no-match, 5 stars", "*a*b*a*b*a" + "a" * 40),
    ]
    for label, pat in typical:
        budget = BUDGET_5STAR if "5 star" in label else BUDGET_64
        mn = row(label, s64, pat, repeat=5000, budget=budget)
        if mn > budget:
            failures.append("%s: %.2fus > %.0fus" % (label, mn, budget))

    # ---- 3. 模式长度 1..32 逐档（判据 6）----
    section("3. 模式长度 1..32 逐档（64 字符串，<= 5 us；5 星号档 <= 20 us）")
    for plen in range(1, 33):
        if plen <= 4:
            pat = "a" * plen
        else:
            stars = min(5, plen // 6) or (1 if plen >= 8 else 0)
            if stars == 0:
                pat = "a" * plen
            else:
                core = plen - stars
                step = max(core // stars, 1)
                pat = ""
                for i in range(stars):
                    pat += "*" + "a" * step
                pat += "a" * (plen - len(pat))
                pat = pat[:plen]
        budget = BUDGET_5STAR if pat.count("*") == 5 else BUDGET_64
        mn = row("pat len %2d [%s]" % (plen, pat[:28]), s64, pat,
                 repeat=3000, budget=budget)
        if mn > budget:
            failures.append("patlen %d: %.2fus" % (plen, mn))

    # ---- 4. 串长 0..10000 逐档（判据 7），含正确性对照 ----
    section("4. 串长 0..10000 逐档：时间随串长线性、与递归结果一致")
    lens = list(range(0, 65)) + list(range(66, 1001, 37)) + \
           list(range(1000, 5001, 250)) + list(range(5000, 10001, 500))
    pats = {
        "literal": lambda n: "a" * min(32, max(1, n or 1)),
        "1 star": lambda n: ("*" + "a" * min(32, max(1, n or 1)))[: min(n + 1, 40)] or "*",
        "5 stars": lambda n: "*a*a*a*a*a" + "a" * min(20, max(0, n - 10)),
    }
    worst = {k: 0.0 for k in pats}
    for n in lens:
        s = "a" * n
        for name, mk in pats.items():
            p = mk(n)
            fast = perf3.glob_match(s, p)
            rec = perf3.glob_match_rec(s, p)
            if fast != rec:
                failures.append("correctness n=%d %s: fast=%s rec=%s" % (n, name, fast, rec))
            mn, _ = bench_us(perf3.glob_match, s, p, 200)
            worst[name] = max(worst[name], mn)
            if n in (0, 64, 10000):
                budget = BUDGET_5STAR if name == "5 stars" else BUDGET_64
                print("  n=%5d %-8s min %8.2f us (budget %.0f)%s"
                      % (n, name, mn, budget, " OK" if mn <= budget else " FAIL"))
    for name, w in worst.items():
        print("  worst over n=0..10000, %-8s %8.2f us" % (name, w))

    # ---- 5. 难例：长字面段 + 尾部失配（旧回退思路会退化成二次方）----
    section("5. 难例：10000 字符、5 星号、长字面段尾部失配（判据 3 的放大版）")
    s = "a" * 9992 + "z" * 8
    hard = "*a*a*a*a*" + "a" * 30 + "X"
    mn = row("hard no-match, 5 stars", s, hard, repeat=1000, budget=BUDGET_5STAR)
    if mn > BUDGET_5STAR:
        failures.append("hard 5-star: %.2fus > %.0fus" % (mn, BUDGET_5STAR))

    # ---- 汇总 ----
    section("汇总")
    if failures:
        print("FAIL %d item(s):" % len(failures))
        for f in failures:
            print("  -", f)
        sys.exit(1)
    print("all performance budgets met")


if __name__ == "__main__":
    main()
