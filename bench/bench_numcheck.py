# -*- coding: utf-8 -*-
"""numcheck 专项基准与 SLA 门禁。

测量层次（各自回答题面的一个数字）：
  1. C 快核单次判定：build/plain/bench_numcheck 多轮最佳 ns/次
     （AVX2 公共符号，含运行时分发）——题面“判一次 <= 20 ns”；
  2. C 批量 1M×60 字符：同一二进制的 NCBENCH batch1m_best_ms
     （单遍 AVX 融合内核）——题面“一百万条 <= 20 ms”；
  3. Python ctypes 边界下的 1M 批量：本脚本直接计时一次 ctypes 调用，
     证明从 Python 侧触发也在预算内；
  4. 旧 Python 逐字符判定（~1.1us/条）对照，计算 native 快核加速比
     ——题面“比现在快五十倍”；
  5. 逐条 ctypes 调用的边界开销作为诚实参照（这正是必须用批量 API 的原因）。

结果写 artifacts/numcheck_bench.json；任一门禁不过退出码 1。
"""
import ctypes
import json
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(ROOT, "python"))

import numcheck  # noqa: E402
import numdata  # noqa: E402

C_BENCH = os.path.join(ROOT, "build", "plain", "bench_numcheck")
ART_DIR = os.path.join(ROOT, "artifacts")
RESULT_JSON = os.path.join(ART_DIR, "numcheck_bench.json")
REPORT_TXT = os.path.join(ROOT, "data", "report_numbers.txt")

SINGLE_BUDGET_NS = 20.0
BATCH_BUDGET_MS = 20.0
SPEEDUP_MIN = 50.0
PY_CORPUS_K = 4096
BATCH_N = 1_000_000


def ensure_c_bench():
    if not os.path.exists(C_BENCH):
        subprocess.run(["make", "-C", ROOT, "build/plain/bench_numcheck"],
                       check=True)


def run_c_bench():
    """运行 C 基准二进制，返回 (returncode, metrics_dict, 全文输出)。"""
    ensure_c_bench()
    p = subprocess.run([C_BENCH], capture_output=True, text=True, timeout=240)
    metrics = {}
    for line in p.stdout.splitlines():
        if line.startswith("NCBENCH "):
            body = line[len("NCBENCH "):]
            if "=" in body:
                k, v = body.split("=", 1)
                k, v = k.strip(), v.strip()
                try:
                    metrics[k] = float(v)
                except ValueError:
                    metrics[k] = v
    return p.returncode, metrics, p.stdout + (p.stderr or "")


def time_python_slow_judge(corpus, rounds=50):
    """旧 Python 逐字符判定的持续均摊 ns/次（与题面 1.1us 同形态）。"""
    fn = numdata.slow_is_number_loop
    for s in corpus[:200]:
        fn(s)
    calls = 0
    t0 = time.perf_counter()
    for _ in range(rounds):
        for s in corpus:
            fn(s)
            calls += 1
    return (time.perf_counter() - t0) / calls * 1e9


def time_python_regex_judge(corpus, rounds=20):
    fn = numdata.slow_is_number_regex
    for s in corpus[:200]:
        fn(s)
    calls = 0
    t0 = time.perf_counter()
    for _ in range(rounds):
        for s in corpus:
            fn(s)
            calls += 1
    return (time.perf_counter() - t0) / calls * 1e9


def time_ctypes_single(corpus, reps=200000):
    """逐条过 ctypes 的真实边界开销（含 bytes 编码前的 str->bytes）。"""
    data = [s.encode("ascii") for s in corpus]
    lib = numcheck._LIB
    for i in range(200):
        numcheck.is_number(data[i % len(data)])
    t0 = time.perf_counter()
    for i in range(reps):
        numcheck.is_number(data[i % len(data)])
    return (time.perf_counter() - t0) / reps * 1e9


def bench_python_batch_1m(n=BATCH_N, runs=7, verify_oracle=True):
    """从 Python 经一次 ctypes 调用处理 n 条 60 字符行；best-of-runs。"""
    records = numdata.generate_60_corpus(n, seed=20261211)
    t_gen0 = time.perf_counter()
    buf = numdata.records_to_text(records).encode("utf-8")
    gen_ms = (time.perf_counter() - t_gen0) * 1e3

    cap = n + 1
    verdicts = (ctypes.c_uint8 * cap)()
    lib = numcheck._LIB
    lib.nc_classify_lines(buf, len(buf), verdicts, cap, None)  # warm

    samples = []
    got_n = 0
    for _ in range(runs):
        t0 = time.perf_counter()
        got_n = lib.nc_classify_lines(buf, len(buf), verdicts, cap, None)
        samples.append((time.perf_counter() - t0) * 1e3)
    best_ms = min(samples)
    valid_sum = sum(verdicts[:got_n]) if got_n else 0

    oracle_valid = None
    if verify_oracle:
        oracle_valid = sum(1 for s in records if numdata.oracle_is_number(s))

    return {
        "n": n,
        "bytes": len(buf),
        "runs_ms": [round(x, 4) for x in samples],
        "best_ms": round(best_ms, 4),
        "median_ms": round(sorted(samples)[len(samples) // 2], 4),
        "ns_per_record": round(best_ms * 1e6 / n, 3),
        "ctypes_records": got_n,
        "c_verdict_valid": int(valid_sum),
        "python_oracle_valid": oracle_valid,
        "oracle_match": (oracle_valid is None or valid_sum == oracle_valid),
        "generate_encode_ms": round(gen_ms, 2),
    }


def story_10k():
    """复现题面“一万条 110ms、判定占一成”的旧形态并对照新批量。"""
    if os.path.exists(REPORT_TXT):
        with open(REPORT_TXT, "rb") as f:
            buf = f.read()
        records = num_pipeline_records_from_bytes(buf)
    else:
        records = numdata.generate_records(10000)
        buf = numdata.records_to_text(records).encode("utf-8")
    n = len(records)

    t0 = time.perf_counter()
    old_valid = 0
    for s in records:
        old_valid += numdata.slow_is_number_loop(s)
    old_judge_ms = (time.perf_counter() - t0) * 1e3

    t0 = time.perf_counter()
    _v, _l, st, nn = numcheck.classify_lines_ex(buf)
    new_batch_ms = (time.perf_counter() - t0) * 1e3

    return {
        "n": n,
        "old_python_judge_ms": round(old_judge_ms, 3),
        "old_python_ns_per_call": round(old_judge_ms * 1e6 / n, 1),
        "new_c_batch_rich_ms": round(new_batch_ms, 4),
        "new_c_ns_per_record": round(new_batch_ms * 1e6 / nn, 2),
        "old_valid": int(old_valid),
        "new_valid": int(st.valid),
        "agree": old_valid == int(st.valid),
        "judge_speedup_x": round(old_judge_ms / max(new_batch_ms, 1e-9), 1),
    }


def num_pipeline_records_from_bytes(buf):
    """把上报文本按行解成 str（仅用于旧形态逐条约时；与管道同分行语义）。"""
    lines = buf.split(b"\n")
    if lines and lines[-1] == b"":
        lines.pop()
    out = []
    for ln in lines:
        if ln.endswith(b"\r"):
            ln = ln[:-1]
        out.append(ln.decode("utf-8", errors="replace"))
    return out


def main():
    print("=" * 76)
    print("numcheck 专项基准（C AVX2 快核 + ctypes 批量 + Python 旧判定对照）")
    print("=" * 76)

    rc, cm, ctext = run_c_bench()
    for line in ctext.splitlines():
        if line.startswith("NCBENCH"):
            print("  " + line)

    corpus = numdata.generate_60_corpus(PY_CORPUS_K, seed=424242)
    py_ns = time_python_slow_judge(corpus)
    py_re_ns = time_python_regex_judge(corpus)
    ct_single_ns = time_ctypes_single(corpus)
    print("\nPython 旧判定（60 字符语料 %d 条轮换，持续均摊）：" % PY_CORPUS_K)
    print("  纯 Python 字符循环 : %8.1f ns/次" % py_ns)
    print("  预编译正则 fullmatch: %8.1f ns/次" % py_re_ns)
    print("  逐条 ctypes 调用    : %8.1f ns/次（封送边界，不可用于 20ns 预算）"
          % ct_single_ns)

    print("\nPython 侧一次 ctypes 调用处理 1,000,000 条 ×60 字符：")
    py_batch = bench_python_batch_1m()
    print("  runs(ms)=%s best=%.3f ms median=%.3f ms  %.2f ns/条"
          % (py_batch["runs_ms"], py_batch["best_ms"], py_batch["median_ms"],
             py_batch["ns_per_record"]))
    print("  判定 valid=%d，Python 独立预言机 valid=%d，一致=%s；"
          "造数+编码 %.1f ms（不计入 SLA）"
          % (py_batch["c_verdict_valid"], py_batch["python_oracle_valid"],
             py_batch["oracle_match"], py_batch["generate_encode_ms"]))

    print("\n题面一万条故事复现（旧 Python 逐条判定 vs 新 C 批量）：")
    story = story_10k()
    print("  旧判定 %d 条：%.2f ms（%.1f ns/条），valid=%d"
          % (story["n"], story["old_python_judge_ms"],
             story["old_python_ns_per_call"], story["old_valid"]))
    print("  新 C 批量(含标签统计)：%.3f ms（%.2f ns/条），valid=%d，口径一致=%s，"
          "判定阶段加速 %.1f×"
          % (story["new_c_batch_rich_ms"], story["new_c_ns_per_record"],
             story["new_valid"], story["agree"], story["judge_speedup_x"]))

    c_single = float(cm.get("single_avg_ns", 1e9))
    c_hot = float(cm.get("single_hot60_ns", 1e9))
    c_batch = float(cm.get("batch1m_best_ms", 1e9))
    speedup = py_ns / c_single

    gates = {
        "c_bench_rc0": rc == 0,
        "single_ns_le_20": c_single <= SINGLE_BUDGET_NS,
        "hot60_ns_le_20": c_hot <= SINGLE_BUDGET_NS,
        "c_batch_1m_ms_le_20": c_batch <= BATCH_BUDGET_MS,
        "py_ctypes_batch_1m_ms_le_20": py_batch["best_ms"] <= BATCH_BUDGET_MS,
        "py_batch_oracle_match": bool(py_batch["oracle_match"]),
        "speedup_vs_python_ge_50": speedup >= SPEEDUP_MIN,
        "story_10k_oracle_agree": story["agree"],
    }
    print("\nSLA 门禁：")
    for k, ok in gates.items():
        print("  [%s] %s" % ("PASS" if ok else "FAIL", k))
    print("  加速比：Python 旧判定 %.1f ns / C 快核最佳 %.2f ns = %.1f×（要求 ≥50×）"
          % (py_ns, c_single, speedup))

    result = {
        "schema": "numcheck-bench/v1",
        "thresholds": {"single_ns": SINGLE_BUDGET_NS,
                        "batch_1m_ms": BATCH_BUDGET_MS,
                        "speedup_min": SPEEDUP_MIN},
        "c_bench_metrics": {k: v for k, v in cm.items()},
        "python_baseline_ns": {"char_loop": round(py_ns, 2),
                               "regex": round(py_re_ns, 2),
                               "ctypes_single_call": round(ct_single_ns, 1)},
        "python_ctypes_batch_1m": py_batch,
        "story_10k": story,
        "speedup_py_vs_c_native_x": round(speedup, 1),
        "gates": gates,
        "all_pass": all(gates.values()),
    }
    os.makedirs(ART_DIR, exist_ok=True)
    with open(RESULT_JSON, "w", encoding="utf-8") as f:
        json.dump(result, f, ensure_ascii=False, indent=2)
        f.write("\n")
    print("\n结果已写 %s" % RESULT_JSON)
    if not all(gates.values()):
        print("NUMCHECK BENCH GATE FAILED")
        return 1
    print("NUMCHECK BENCH ALL PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
