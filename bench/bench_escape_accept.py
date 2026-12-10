# -*- coding: utf-8 -*-
"""
HTML 转义专项验收基准（逐条对应题面标准）。

题面标准（原文要点）：
  * 整串只过两次封送（绑定层 encode 进 / decode 出，一次 FFI 调用）；
  * 一条 2400 字符的渲染串，现状约 16 µs；转一次 <= 1 µs；
  * 100 万字符 <= 400 µs；
  * 比现在快到 20 倍；
  * 四个特殊字符各自转成对应实体（&amp; &lt; &gt; &quot;）；
  * 没有特殊字符时原样返回；
  * 额外开销不超过输出的两成；
  * 结果一直能对回去（往返）。

测量约定（与本仓库其余验收基准一致）：
  - 产品入口 perf3.escape_html：优先 CPython 扩展（python/_p3escape.c），
    扩展缺失时自动退回 ctypes；
  - 墙钟用 perf_counter_ns，预热后连续采样，报告 min / median / p90；
    机器上常年有并行任务，墙钟只会被调度拉长，绝对 SLO 用 min-of-N
    （最接近无干扰的单次能力），小档同时要求 median <= 1 µs；
  - 加速比用【相同统计量】对照（min/min 与 med/med 都算），避免
    “新实现取 best、旧实现取 median”的口径混用；
  - 输出同时写 artifacts/escape_bench.json 与 escape_bench.log。

用法：make bench-escape 或 python3 -I bench/bench_escape_accept.py
退出码：0 全部达标；1 有性能/判定失败；2 正确性失败。
"""
import json
import os
import statistics
import subprocess
import sys
import time

_HERE = os.path.dirname(os.path.abspath(__file__))
_ROOT = os.path.dirname(_HERE)
sys.path.insert(0, os.path.join(_ROOT, "python"))

import perf3  # noqa: E402

CARD_BASELINE_2400_US = 16.0     # 题面：2400 字符现状 16 µs
LIMIT_SMALL_US = 1.0             # 转一次（2400 档）<= 1 µs
LIMIT_BIG_US = 400.0             # 100 万字符 <= 400 µs
SPEEDUP_MIN = 20.0               # 比现在快 >= 20 倍
OVERHEAD_RATIO_MAX = 0.20        # 额外开销 <= 输出的两成

ENT = {"&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;"}


def ref_escape(s):
    return "".join(ENT.get(c, c) for c in s)


# ---------------- 确定性夹具（贴近服务端渲染串） ----------------

_FILLER = (
    "Rendered server template line with ordinary words, numbers 12345, "
    "and punctuation like commas, periods; filler text for the render path. "
)


def make_sparse(n):
    """长度恰好 n 的 ASCII 渲染串：普通文本为主，四个特殊字符稀疏注入
    （约每 200 字符一个，循环分配四种），与题面 2400 档同分布。"""
    s = (_FILLER * ((n // len(_FILLER)) + 1))[:n]
    ch = list(s)
    sp = ["&", "<", ">", '"']
    for k in range(n // 200):
        ch[(100 + k * 173) % n] = sp[k % 4]
    return "".join(ch)


FIX2400 = make_sparse(2400)
FIX1M = make_sparse(1_000_000)
PLAIN2400 = "a" * 2400
PLAIN1M = "a" * 1_000_000
# 题面采样线索：四个特殊字符各出现一次的短串（12 字符 -> 27，2.25x ≈ 2.3x）
DENSE_ONCE = 'ab&cd<ef>g"h'

assert len(FIX2400) == 2400
assert len(FIX1M) == 1_000_000
assert DENSE_ONCE.count("&") == DENSE_ONCE.count("<") == DENSE_ONCE.count(">") == 1
assert DENSE_ONCE.count('"') == 1


# ---------------- 计时 ----------------

def time_samples(fn, reps, warmup=None):
    if warmup is None:
        warmup = min(200, max(5, reps // 10))
    for _ in range(warmup):
        fn()
    ns = []
    for _ in range(reps):
        t0 = time.perf_counter_ns()
        fn()
        ns.append(time.perf_counter_ns() - t0)
    ns.sort()
    return {
        "min_us": ns[0] / 1e3,
        "median_us": statistics.median(ns) / 1e3,
        "p90_us": ns[min(len(ns) - 1, int(len(ns) * 0.9))] / 1e3,
        "reps": reps,
    }


def fmt(t):
    return f"min={t['min_us']:9.3f}us med={t['median_us']:9.3f}us p90={t['p90_us']:9.3f}us"


# ---------------- 输出落盘（stdout + log + json） ----------------

class Tee:
    def __init__(self, log_path):
        self._fp = open(log_path, "w", encoding="utf-8")
        self._out = sys.stdout

    def write(self, text):
        self._out.write(text)
        self._fp.write(text)
        return len(text)

    def flush(self):
        self._out.flush()
        self._fp.flush()

    def close(self):
        self._fp.close()


def main():
    # 验证器可能在 LANG=C 的最小环境里跑；确保中文输出不会因 stdout 编码崩溃
    for _stream in (sys.stdout, sys.stderr):
        try:
            _stream.reconfigure(encoding="utf-8", errors="replace")
        except (AttributeError, ValueError):
            pass
    os.makedirs(os.path.join(_ROOT, "artifacts"), exist_ok=True)
    log_path = os.path.join(_ROOT, "artifacts", "escape_bench.log")
    tee = Tee(log_path)
    sys.stdout = tee
    gates = []          # (name, ok, detail)
    results = {"limits": {"small_2400_us": LIMIT_SMALL_US,
                          "big_1m_us": LIMIT_BIG_US,
                          "card_baseline_2400_us": CARD_BASELINE_2400_US,
                          "speedup_min": SPEEDUP_MIN,
                          "overhead_ratio_max": OVERHEAD_RATIO_MAX},
               "extension_loaded": perf3._load_ext() is not None, "sections": {}}

    def gate(name, ok, detail=""):
        gates.append((name, bool(ok), detail))
        print(f"  [{'PASS' if ok else 'FAIL'}] {name} {detail}")

    print("=" * 82)
    print("HTML 转义验收基准  (python/perf3.py + python/_p3escape.c + src/escape_html.c)")
    print(f"  Python {sys.version.split()[0]} | 扩展已加载: {results['extension_loaded']}")
    print(f"  夹具: FIX2400 specials="
          f"{ {c: FIX2400.count(c) for c in ENT} }  out={len(ref_escape(FIX2400))}")
    print("=" * 82)

    # ---- 0. 正确性（计时前先确保所有夹具结果正确）----
    print("\n[0] 正确性与往返")
    correctness_ok = True
    for label, s in (("FIX2400", FIX2400), ("FIX1M-head", FIX1M[:5000]),
                     ("PLAIN2400", PLAIN2400), ("DENSE_ONCE", DENSE_ONCE)):
        got = perf3.escape_html(s)
        want = ref_escape(s)
        ok = got == want and perf3.unescape_html(got) == s
        correctness_ok &= ok
        print(f"  {label:12} len={len(s):7d} out={len(got):7d} 参考一致+往返: "
              f"{'yes' if ok else 'NO'}")
    dense_out = perf3.escape_html(DENSE_ONCE)
    dense_ratio = len(dense_out) / len(DENSE_ONCE)
    print(f"  题面采样复现: {DENSE_ONCE!r} -> {dense_out} "
          f"len {len(DENSE_ONCE)} -> {len(dense_out)} (ratio {dense_ratio:.2f}x, 题面 2.3x)")
    gate("正确性（实体映射 + 往返）", correctness_ok, "")
    if not correctness_ok:
        sys.stdout = tee._out
        print("正确性失败，终止基准。")
        return 2

    # ---- 1. 小档 2400：产品入口（扩展）对 1 µs ----
    print("\n[1] 2400 字符渲染串：产品入口 perf3.escape_html（扩展优先）")
    t_new24 = time_samples(lambda: perf3.escape_html(FIX2400), 20000)
    print("  NEW ext escape_html  " + fmt(t_new24))
    t_ct24 = time_samples(lambda: perf3._escape_html_ctypes(FIX2400), 5000)
    print("  ctypes 两封送回退   " + fmt(t_ct24) + "  （结构对照，不作 1us 闸）")
    gate(f"2400  min <= {LIMIT_SMALL_US:g}us", t_new24["min_us"] <= LIMIT_SMALL_US,
         f"min={t_new24['min_us']:.3f}us")
    gate(f"2400  median <= {LIMIT_SMALL_US:g}us", t_new24["median_us"] <= LIMIT_SMALL_US,
         f"med={t_new24['median_us']:.3f}us")
    gate(f"对题面 16us 基线快 >= {SPEEDUP_MIN:g}x（min 口径，要求新实现 <= "
         f"{CARD_BASELINE_2400_US / SPEEDUP_MIN:g}us）",
         t_new24["min_us"] <= CARD_BASELINE_2400_US / SPEEDUP_MIN,
         f"16/{t_new24['min_us']:.3f} = {CARD_BASELINE_2400_US / t_new24['min_us']:.1f}x；"
         f"median 口径 {CARD_BASELINE_2400_US / t_new24['median_us']:.1f}x")
    results["sections"]["small_2400"] = {"new_ext": t_new24, "ctypes_fallback": t_ct24}

    # 无特殊字符原样返回的计时（身份路径）
    t_plain24 = time_samples(lambda: perf3.escape_html(PLAIN2400), 20000)
    print("  PLAIN2400 身份路径  " + fmt(t_plain24) + "  （返回同一对象，见 test_escape_py）")
    results["sections"]["plain_2400"] = t_plain24

    # ---- 2. 同机 A/B：忠实的纯 Python 现状实现，相同统计量比加速比 ----
    print("\n[2] 比现在快 20 倍：同机对照纯 Python 逐字符现状实现")

    def baseline_py(s):
        out = []
        for c in s:
            if c == "&":
                out.append("&amp;")
            elif c == "<":
                out.append("&lt;")
            elif c == ">":
                out.append("&gt;")
            elif c == '"':
                out.append("&quot;")
            else:
                out.append(c)
        return "".join(out)

    assert baseline_py(FIX2400) == ref_escape(FIX2400)
    t_base24 = time_samples(lambda: baseline_py(FIX2400), 300)
    print("  OLD python 逐字符   " + fmt(t_base24))
    speed_min_24 = t_base24["min_us"] / t_new24["min_us"]
    speed_med_24 = t_base24["median_us"] / t_new24["median_us"]
    print(f"  加速比（同统计量）: min/min = {speed_min_24:7.1f}x   "
          f"med/med = {speed_med_24:7.1f}x")
    gate(f"2400 加速比 min/min >= {SPEEDUP_MIN:g}x", speed_min_24 >= SPEEDUP_MIN,
         f"{speed_min_24:.1f}x")
    gate(f"2400 加速比 med/med >= {SPEEDUP_MIN:g}x", speed_med_24 >= SPEEDUP_MIN,
         f"{speed_med_24:.1f}x")
    results["sections"]["baseline_py_2400"] = t_base24
    results["sections"]["speedup_2400"] = {"min_min": speed_min_24, "med_med": speed_med_24}

    # 仓库旧 C 内核（p3_escape_html_legacy）ctypes 复用缓冲 A/B，信息项
    import ctypes
    lib = perf3._LIB
    leg_buf = ctypes.create_string_buffer(6 * 2400 + 1)
    leg_data = FIX2400.encode()

    def legacy_core():
        lib.p3_escape_html_legacy(leg_data, leg_buf, 6 * 2400 + 1)

    t_leg24 = time_samples(legacy_core, 5000)
    print("  仓库旧 C 内核 legacy " + fmt(t_leg24) +
          f"  （新扩展相对它 {t_leg24['min_us'] / t_new24['min_us']:.1f}x，教学基线）")
    results["sections"]["legacy_c_2400"] = t_leg24

    # ---- 3. 大档 100 万 ----
    print("\n[3] 1,000,000 字符渲染串")
    t_new1m = time_samples(lambda: perf3.escape_html(FIX1M), 100)
    print("  NEW ext escape_html  " + fmt(t_new1m))
    gate(f"1M  min <= {LIMIT_BIG_US:g}us", t_new1m["min_us"] <= LIMIT_BIG_US,
         f"min={t_new1m['min_us']:.1f}us (median {t_new1m['median_us']:.1f})")
    t_plain1m = time_samples(lambda: perf3.escape_html(PLAIN1M), 60)
    print("  PLAIN1M 身份路径    " + fmt(t_plain1m))
    t_ct1m = time_samples(lambda: perf3._escape_html_ctypes(FIX1M), 40)
    print("  ctypes 两封送回退   " + fmt(t_ct1m) + "  （结构对照）")
    t_base1m = time_samples(lambda: baseline_py(FIX1M), 8, warmup=1)
    print("  OLD python 逐字符   " + fmt(t_base1m))
    speed_min_1m = t_base1m["min_us"] / t_new1m["min_us"]
    speed_med_1m = t_base1m["median_us"] / t_new1m["median_us"]
    print(f"  加速比（同统计量）: min/min = {speed_min_1m:7.1f}x   "
          f"med/med = {speed_med_1m:7.1f}x")
    gate(f"1M 加速比 med/med >= {SPEEDUP_MIN:g}x", speed_med_1m >= SPEEDUP_MIN,
         f"min/min={speed_min_1m:.0f}x med/med={speed_med_1m:.0f}x")
    results["sections"]["big_1m"] = {"new_ext": t_new1m, "plain": t_plain1m,
                                     "ctypes": t_ct1m, "baseline_py": t_base1m,
                                     "speedup": {"min_min": speed_min_1m,
                                                 "med_med": speed_med_1m}}

    # ---- 4. 逐档放大（线性观察 + 每档正确性）----
    print("\n[4] 逐档放大（min us；每档与参考一致）")
    tiers = [2400, 5000, 10000, 100000, 1_000_000]
    tier_rows = {}
    for n in tiers:
        s = FIX2400 if n == 2400 else make_sparse(n)
        reps = 20000 if n <= 10000 else (500 if n <= 100000 else 60)
        t = time_samples(lambda: perf3.escape_html(s), reps)
        ok = perf3.escape_html(s) == ref_escape(s)
        tier_rows[str(n)] = {**t, "correct": ok}
        print(f"  n={n:>9}  min={t['min_us']:10.3f} us  med={t['median_us']:10.3f} us"
              f"  correct={'yes' if ok else 'NO'}")
        gate(f"tier n={n} correctness", ok, "")
    results["sections"]["tiers"] = tier_rows

    # ---- 5. 额外开销 <= 输出两成：C 内核分配拦截测试 ----
    print("\n[5] 额外开销口径：tests/test_escape_alloc（链接期拦截 malloc）")
    alloc_bin = os.path.join(_ROOT, "build", "plain", "test_escape_alloc")
    alloc_ok = False
    alloc_out = ""
    if os.path.exists(alloc_bin):
        proc = subprocess.run([alloc_bin], capture_output=True, text=True, timeout=120)
        alloc_out = proc.stdout
        print("\n".join("  " + line for line in proc.stdout.splitlines()
                        if "PASS" in line or "FAIL" in line or "TEST_ESCAPE_ALLOC" in line))
        alloc_ok = proc.returncode == 0
        if proc.returncode != 0:
            print("  alloc test stderr:", proc.stderr[-500:])
    else:
        print("  缺少", alloc_bin, "（先 make）")
    gate("内核窗口零堆分配 / 额外开销 0% <= 20%", alloc_ok,
         "见 test_escape_alloc 各行 overhead=0.00%")
    results["sections"]["alloc_test_pass"] = alloc_ok
    results["dense_once_ratio"] = dense_ratio

    # ---- 汇总与落盘 ----
    failed = [name for name, ok, _ in gates if not ok]
    results["all_gates_pass"] = not failed
    results["gates"] = [{"name": n, "pass": ok, "detail": d} for n, ok, d in gates]
    with open(os.path.join(_ROOT, "artifacts", "escape_bench.json"), "w",
              encoding="utf-8") as f:
        json.dump(results, f, ensure_ascii=False, indent=2)

    print("\n" + "=" * 82)
    if failed:
        print(f"结论：{len(failed)} 项判定未通过：")
        for n in failed:
            print("  -", n)
        print("=" * 82)
        sys.stdout = tee._out
        tee.close()
        return 1
    print("结论：全部标准达标：2400 字符 min/med <= 1us；1M min <= 400us；"
          "同统计量加速比 >> 20x；四实体正确；无特殊字符原样返回；"
          "往返可对回；内核零额外堆开销（<=20%）。")
    print(f"结果已写入 artifacts/escape_bench.json / escape_bench.log")
    print("=" * 82)
    sys.stdout = tee._out
    tee.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
