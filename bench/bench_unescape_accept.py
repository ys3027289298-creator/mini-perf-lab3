# -*- coding: utf-8 -*-
"""
HTML 实体还原专项验收基准（逐条对应题面标准）。

题面标准（原文要点）：
  * 同样一条 2400 字符的上报串，现状（纯 Python 逐字符实现）约 14 µs；
  * 现状峰值内存约为输出的 1.8 倍；输入 3600 -> 720000（200 倍）时
    耗时约涨 200 倍（线性，说明没有二次复杂度，但绝对吞吐差）；
  * 五个实体各自还原成原字符：&amp; &lt; &gt; &quot; &#39;；
  * 还原结果一直能跟原始串对上（往返）；
  * 还原一次（2400 档）<= 1 µs；
  * 100 万字符 <= 300 µs；
  * 比现在快 >= 15 倍；
  * 没有实体时原样返回（扩展路径返回同一对象）；
  * 峰值内存 <= 输出的 1.2 倍。

测量约定（与本仓库 glob/escape/hash/b64 各验收一致）：
  - 产品入口 perf3.unescape_html：优先 CPython 扩展 _p3unescape
    （python/_p3unescape.c + src/unescape_html.c，SSE2 内核、ASCII 直写
    返回 str 内部缓冲），扩展缺失时回退 ctypes；
  - 墙钟用 perf_counter_ns，预热后连续采样，报告 min / median / p90；
    机器上常年有并行任务，墙钟只会被调度拉长，绝对 SLO 用 min-of-N
    （最接近无干扰的单次能力），小档同时要求 median <= 1 µs；
  - 加速比用【相同统计量】对照（min/min 与 med/med 都算）；
  - 内存比例用 tracemalloc 包住产品入口实测峰值 Python 堆 / 输出字节；
    C 内核窗口的零堆分配另由 tests/test_unescape_alloc 链接期拦截验证；
  - 输出同时写 artifacts/unescape_bench.json 与 unescape_bench.log。

用法：make bench-unescape 或 python3 -I bench/bench_unescape_accept.py
退出码：0 全部达标；1 有性能/内存/判定失败；2 正确性失败。
"""
import json
import os
import statistics
import subprocess
import sys
import time
import tracemalloc

_HERE = os.path.dirname(os.path.abspath(__file__))
_ROOT = os.path.dirname(_HERE)
sys.path.insert(0, os.path.join(_ROOT, "python"))

import perf3  # noqa: E402

# ---- 题面数字闸口（集中一处，便于与题面逐条对账）----
CARD_BASELINE_2400_US = 14.0     # 题面：2400 字符现状 14 µs
LIMIT_SMALL_US = 1.0            # 还原一次（2400 档）<= 1 µs
LIMIT_BIG_US = 300.0            # 100 万字符 <= 300 µs
SPEEDUP_MIN = 15.0               # 比现在快 >= 15 倍
MEM_RATIO_MAX = 1.2              # 峰值内存 <= 输出的 1.2 倍
SCALE_SMALL_N = 3600            # 题面放大线索起点
SCALE_BIG_N = 720_000            # 题面放大线索终点（/3600 == 200）

FIVE_ENT = ["&amp;", "&lt;", "&gt;", "&quot;", "&#39;"]
FIVE_CHAR = ["&", "<", ">", '"', "'"]
ENT_TO_CHAR = dict(zip(FIVE_ENT, FIVE_CHAR))
CHAR_TO_ENT = dict(zip(FIVE_CHAR, FIVE_ENT))

_FILLER = (
    "Frontend report line with ordinary words, numbers 12345, punctuation "
    "like commas and periods; payload text carried from the web client. "
)


def ref_unescape_five(s):
    """独立参考：题面五实体单遍扫描还原（与 C/扩展实现无关）。"""
    out = []
    i, n = 0, len(s)
    while i < n:
        if s[i] == "&":
            for ent, ch in ENT_TO_CHAR.items():
                if s.startswith(ent, i):
                    out.append(ch)
                    i += len(ent)
                    break
            else:
                out.append("&")
                i += 1
        else:
            out.append(s[i])
            i += 1
    return "".join(out)


def ref_escape_five(s):
    """五实体转义参考（模拟前端上报的编码方向，用于往返）。"""
    return "".join(CHAR_TO_ENT.get(c, c) for c in s)


def make_reported(n):
    """长度恰好 n 的「前端上报转义串」。

    约每 200 个原始字符注入一个特殊字符、五种实体循环；按实体展开增量
    反推填充长度，编码后严格 len == n（与 C alloc/bench 夹具同分布）。
    """
    k = n // 200
    if k == 0 and n >= 12:
        k = 1
    expansion = sum(len(FIVE_ENT[j % 5]) - 1 for j in range(k))
    raw_len = n - expansion
    raw = (_FILLER * (raw_len // len(_FILLER) + 1))[:raw_len]
    ch = list(raw)
    for j in range(k):
        ch[(100 + j * 173) % raw_len] = FIVE_CHAR[j % 5]
    raw = "".join(ch)
    out = ref_escape_five(raw)
    assert len(out) == n, (len(out), n)
    return out


FIX2400 = make_reported(2400)
FIX3600 = make_reported(SCALE_SMALL_N)
FIX720K = make_reported(SCALE_BIG_N)
FIX1M = make_reported(1_000_000)
PLAIN2400 = "a" * 2400
PLAIN1M = "a" * 1_000_000
DENSE5 = "ab&amp;cd&lt;ef&gt;g&quot;h&#39;i"   # 五实体各一次
DENSE5_WANT = "ab&cd<ef>g\"h'i"

assert len(FIX2400) == 2400
assert len(FIX3600) == SCALE_SMALL_N
assert len(FIX720K) == SCALE_BIG_N
assert len(FIX1M) == 1_000_000
for e in FIVE_ENT:
    assert DENSE5.count(e) == 1, e
# 题面采样密样例的还原结果
assert ref_unescape_five(DENSE5) == DENSE5_WANT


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


# ---------------- 输出落盘 ----------------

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
    for _stream in (sys.stdout, sys.stderr):
        try:
            _stream.reconfigure(encoding="utf-8", errors="replace")
        except (AttributeError, ValueError):
            pass
    os.makedirs(os.path.join(_ROOT, "artifacts"), exist_ok=True)
    log_path = os.path.join(_ROOT, "artifacts", "unescape_bench.log")
    tee = Tee(log_path)
    sys.stdout = tee
    gates = []
    ext = perf3._load_unescape_ext()
    results = {
        "limits": {"small_2400_us": LIMIT_SMALL_US, "big_1m_us": LIMIT_BIG_US,
                   "card_baseline_2400_us": CARD_BASELINE_2400_US,
                   "speedup_min": SPEEDUP_MIN, "mem_ratio_max": MEM_RATIO_MAX,
                   "scale": {"from": SCALE_SMALL_N, "to": SCALE_BIG_N}},
        "extension_loaded": ext is not None,
        "extension": getattr(ext, "__name__", None),
        "sections": {},
    }

    def gate(name, ok, detail=""):
        gates.append((name, bool(ok), detail))
        print(f"  [{'PASS' if ok else 'FAIL'}] {name} {detail}")

    print("=" * 86)
    print("HTML 实体还原验收基准  (python/perf3.py + python/_p3unescape.c + src/unescape_html.c)")
    print(f"  Python {sys.version.split()[0]} | 扩展已加载: {ext is not None} ({results['extension']})")
    counts = {e: FIX2400.count(e) for e in FIVE_ENT}
    print(f"  夹具: FIX2400 长度={len(FIX2400)} 实体计数={counts} "
          f"还原后长度={len(ref_unescape_five(FIX2400))}")
    print("=" * 86)

    # ---- 0. 正确性（计时前先确认全部夹具）----
    print("\n[0] 正确性：五实体映射 + 往返 + 身份")
    correctness_ok = True
    for ent, ch in zip(FIVE_ENT, FIVE_CHAR):
        got = perf3.unescape_html(ent)
        ok = got == ch
        correctness_ok &= ok
        print(f"  {ent:8} -> {ch!r:6} {'yes' if ok else 'NO'}")
    for label, s, do_rt in (("FIX2400", FIX2400, True),
                            ("FIX1M-head", FIX1M[:5000], False),
                            ("PLAIN2400", PLAIN2400, True),
                            ("DENSE5", DENSE5, True),
                            ("FIX3600", FIX3600, True),
                            ("FIX720K", FIX720K, True)):
        got = perf3.unescape_html(s)
        want = ref_unescape_five(s)
        ok = got == want
        # 往返只对完整夹具要求；定长切片可能正好切断末尾实体，
        # 那时解码器与参考都按残缺实体原样保留（一致性已由 got==want 覆盖）。
        rt = (ref_escape_five(got) == s) if (do_rt and ok) else True
        same_obj = label == "PLAIN2400" and got is s
        correctness_ok &= ok and rt and (same_obj if label == "PLAIN2400" else True)
        print(f"  {label:12} len={len(s):7d} out={len(got):7d} 参考一致: "
              f"{'yes' if ok else 'NO'} 往返: {'yes' if rt else 'no(skip)' if not do_rt else 'NO'}"
              + (" 同对象: yes" if same_obj else ""))
    # 无实体身份（扩展同对象）
    ident = perf3.unescape_html(PLAIN2400) is PLAIN2400
    correctness_ok &= ident
    gate("正确性（五实体映射 + 参考一致 + 往返 + 无实体同对象）", correctness_ok, "")
    if not correctness_ok:
        sys.stdout = tee._out
        print("正确性失败，终止基准。")
        tee.close()
        return 2

    # ---- 1. 小档 2400：产品入口对 1 us ----
    print("\n[1] 2400 字符上报串：产品入口 perf3.unescape_html（扩展优先）")
    t_new24 = time_samples(lambda: perf3.unescape_html(FIX2400), 20000)
    print("  NEW ext unescape   " + fmt(t_new24))
    gate(f"2400  min <= {LIMIT_SMALL_US:g}us", t_new24["min_us"] <= LIMIT_SMALL_US,
         f"min={t_new24['min_us']:.3f}us")
    gate(f"2400  median <= {LIMIT_SMALL_US:g}us", t_new24["median_us"] <= LIMIT_SMALL_US,
         f"med={t_new24['median_us']:.3f}us")
    anchor_limit = CARD_BASELINE_2400_US / SPEEDUP_MIN
    gate(f"对题面 {CARD_BASELINE_2400_US:g}us 基线快 >= {SPEEDUP_MIN:g}x"
         f"（min 口径要求 <= {anchor_limit:.3f}us）",
         t_new24["min_us"] <= anchor_limit,
         f"{CARD_BASELINE_2400_US:g}/{t_new24['min_us']:.3f} = "
         f"{CARD_BASELINE_2400_US / t_new24['min_us']:.1f}x；"
         f"median 口径 {CARD_BASELINE_2400_US / t_new24['median_us']:.1f}x")
    results["sections"]["small_2400"] = {"new_ext": t_new24,
                                         "card_anchor_limit_us": anchor_limit}

    t_plain24 = time_samples(lambda: perf3.unescape_html(PLAIN2400), 20000)
    print("  PLAIN2400 身份路径 " + fmt(t_plain24) + " （返回同一对象，零拷贝）")
    results["sections"]["plain_2400"] = t_plain24

    t_ct24 = time_samples(lambda: perf3._unescape_html_ctypes(FIX2400), 5000)
    print("  ctypes 回退路径    " + fmt(t_ct24) + "  （结构对照，不作 1us 闸）")
    results["sections"]["ctypes_2400"] = t_ct24

    # 仓库旧 C 内核（四实体 strncmp）经 ctypes A/B，信息项
    import ctypes
    lib = perf3._LIB
    legacy_data = FIX2400.encode()
    legacy_buf = ctypes.create_string_buffer(len(legacy_data) + 1)

    def legacy_core():
        lib.p3_unescape_html_legacy(legacy_data, legacy_buf, len(legacy_data) + 1)

    t_leg24 = time_samples(legacy_core, 5000)
    print("  仓库旧 C 内核 legacy " + fmt(t_leg24) +
          f"  （新扩展相对它 {t_leg24['min_us'] / t_new24['min_us']:.1f}x，教学基线）")
    results["sections"]["legacy_c_2400"] = t_leg24

    # ---- 2. 同机 A/B：忠实的纯 Python 现状实现，同统计量比 15x ----
    print(f"\n[2] 比现在快 {SPEEDUP_MIN:g} 倍：同机对照纯 Python 逐字符现状实现")

    def baseline_py(s):
        out = []
        i, n = 0, len(s)
        while i < n:
            if s[i] == "&":
                if s.startswith("&amp;", i):
                    out.append("&"); i += 5; continue
                if s.startswith("&lt;", i):
                    out.append("<"); i += 4; continue
                if s.startswith("&gt;", i):
                    out.append(">"); i += 4; continue
                if s.startswith("&quot;", i):
                    out.append('"'); i += 6; continue
                if s.startswith("&#39;", i):
                    out.append("'"); i += 5; continue
            out.append(s[i]); i += 1
        return "".join(out)

    assert baseline_py(FIX2400) == ref_unescape_five(FIX2400)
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

    # ---- 3. 大档 100 万 ----
    print(f"\n[3] 1,000,000 字符上报串（闸口 min <= {LIMIT_BIG_US:g}us）")
    t_new1m = time_samples(lambda: perf3.unescape_html(FIX1M), 100)
    print("  NEW ext unescape   " + fmt(t_new1m))
    gate(f"1M  min <= {LIMIT_BIG_US:g}us", t_new1m["min_us"] <= LIMIT_BIG_US,
         f"min={t_new1m['min_us']:.1f}us (median {t_new1m['median_us']:.1f})")
    gate(f"1M  median <= {LIMIT_BIG_US:g}us", t_new1m["median_us"] <= LIMIT_BIG_US,
         f"med={t_new1m['median_us']:.1f}us")
    results["sections"]["big_1m"] = {"new_ext": t_new1m}

    t_plain1m = time_samples(lambda: perf3.unescape_html(PLAIN1M), 60)
    print("  PLAIN1M 身份路径   " + fmt(t_plain1m))
    results["sections"]["plain_1m"] = t_plain1m

    t_ct1m = time_samples(lambda: perf3._unescape_html_ctypes(FIX1M), 40)
    print("  ctypes 回退路径   " + fmt(t_ct1m) + "  （结构对照）")
    results["sections"]["ctypes_1m"] = t_ct1m

    t_base1m = time_samples(lambda: baseline_py(FIX1M), 8, warmup=1)
    print("  OLD python 逐字符  " + fmt(t_base1m))
    speed_min_1m = t_base1m["min_us"] / t_new1m["min_us"]
    speed_med_1m = t_base1m["median_us"] / t_new1m["median_us"]
    print(f"  加速比（同统计量）: min/min = {speed_min_1m:7.1f}x   "
          f"med/med = {speed_med_1m:7.1f}x")
    gate(f"1M 加速比 med/med >= {SPEEDUP_MIN:g}x", speed_med_1m >= SPEEDUP_MIN,
         f"min/min={speed_min_1m:.0f}x med/med={speed_med_1m:.0f}x")
    results["sections"]["big_1m"]["baseline_py"] = t_base1m
    results["sections"]["big_1m"]["speedup"] = {"min_min": speed_min_1m,
                                                "med_med": speed_med_1m}

    # ---- 4. 逐档放大（含题面 3600 -> 720000 的 200 倍线索）----
    print("\n[4] 逐档放大（min us；每档与参考一致）")
    tiers = [2400, 3600, 10000, 100000, 720000, 1_000_000]
    tier_rows = {}
    t3600_min = None
    t720k_min = None
    for n in tiers:
        s = {2400: FIX2400, 3600: FIX3600, 720000: FIX720K, 1_000_000: FIX1M}.get(n) \
            if n in (2400, 3600, 720000, 1_000_000) else make_reported(n)
        reps = 20000 if n <= 10000 else (500 if n <= 100000 else 60)
        t = time_samples(lambda: perf3.unescape_html(s), reps)
        ok = perf3.unescape_html(s) == ref_unescape_five(s)
        tier_rows[str(n)] = {**t, "correct": ok}
        if n == SCALE_SMALL_N:
            t3600_min = t["min_us"]
        if n == SCALE_BIG_N:
            t720k_min = t["min_us"]
        print(f"  n={n:>9}  min={t['min_us']:10.3f} us  med={t['median_us']:10.3f} us"
              f"  correct={'yes' if ok else 'NO'}")
        gate(f"tier n={n} correctness", ok, "")
    if t3600_min and t720k_min:
        input_ratio = SCALE_BIG_N / SCALE_SMALL_N
        time_ratio = t720k_min / t3600_min
        print(f"  题面放大线索复现: 输入 {SCALE_SMALL_N}->{SCALE_BIG_N} "
              f"({input_ratio:g}x)，新内核 min 耗时 {t3600_min:.3f}->"
              f"{t720k_min:.1f}us ({time_ratio:.1f}x，线性)")
        results["sections"]["scaling"] = {"input_ratio": input_ratio,
                                          "time_ratio_min": time_ratio,
                                          "t3600_min_us": t3600_min,
                                          "t720k_min_us": t720k_min}
    results["sections"]["tiers"] = tier_rows

    # ---- 5. 内存：产品入口 tracemalloc 比例闸 + C 内核分配拦截 ----
    print(f"\n[5] 峰值内存 <= 输出 {MEM_RATIO_MAX:g}x")
    mem_rows = {}
    mem_ok = True
    for n, s in ((2400, FIX2400), (SCALE_BIG_N, FIX720K), (1_000_000, FIX1M)):
        out = perf3.unescape_html(s)          # 预热
        assert out == ref_unescape_five(s)
        tracemalloc.start(10)
        out = perf3.unescape_html(s)
        _, peak = tracemalloc.get_traced_memory()
        tracemalloc.stop()
        out_bytes = len(out.encode("ascii"))
        ratio = peak / out_bytes
        mem_rows[str(n)] = {"peak_pyheap": peak, "out_bytes": out_bytes, "ratio": ratio}
        row_ok = ratio <= MEM_RATIO_MAX
        mem_ok &= row_ok
        print(f"  product n={n:8d} out={out_bytes:8d} peak={peak:9d} "
              f"peak/out={ratio:.4f} => {'PASS' if row_ok else 'FAIL'}")
    gate(f"产品入口 tracemalloc 峰值/输出 <= {MEM_RATIO_MAX:g}（三档）", mem_ok,
         "最差档 ratio=" + f"{max(r['ratio'] for r in mem_rows.values()):.4f}")
    results["sections"]["memory_tracemalloc"] = mem_rows

    alloc_bin = os.path.join(_ROOT, "build", "plain", "test_unescape_alloc")
    alloc_ok = False
    if os.path.exists(alloc_bin):
        proc = subprocess.run([alloc_bin], capture_output=True, text=True, timeout=120)
        alloc_out = proc.stdout
        for line in proc.stdout.splitlines():
            if "FAIL" in line or "TEST_UNESCAPE_ALLOC" in line:
                print("  " + line)
        alloc_ok = proc.returncode == 0
        if proc.returncode != 0:
            print("  alloc test stderr:", proc.stderr[-500:])
    else:
        print("  缺少", alloc_bin, "（先 make）")
    gate("C 内核窗口零堆分配（tests/test_unescape_alloc 链接期拦截）", alloc_ok,
         "kernel allocs=0 total=0")
    results["sections"]["alloc_test_pass"] = alloc_ok

    # ---- 汇总落盘 ----
    failed = [name for name, ok, _ in gates if not ok]
    results["all_gates_pass"] = not failed
    results["gates"] = [{"name": n, "pass": ok, "detail": d} for n, ok, d in gates]
    with open(os.path.join(_ROOT, "artifacts", "unescape_bench.json"), "w",
              encoding="utf-8") as f:
        json.dump(results, f, ensure_ascii=False, indent=2)

    print("\n" + "=" * 86)
    if failed:
        print(f"结论：{len(failed)} 项判定未通过：")
        for n in failed:
            print("  -", n)
        print("=" * 86)
        sys.stdout = tee._out
        tee.close()
        return 1
    print("结论：全部标准达标：2400 min/med <= 1us 且 <= 14/15 锚点；"
          "1M min/med <= 300us；同统计量加速比 >> 15x；五实体正确；"
          "无实体同对象原样返回；往返可对回；峰值内存 <= 1.2x 输出；"
          "C 内核零堆分配。")
    print("结果已写入 artifacts/unescape_bench.json / unescape_bench.log")
    print("=" * 86)
    sys.stdout = tee._out
    tee.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
