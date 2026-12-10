# -*- coding: utf-8 -*-
"""
bench_upper_accept.py —— p3_upper 任务的 Python/ctypes 侧验收。

与 tests/test_upper.c（C 内核硬门限：200ns@1200、800us@1M、20x 锚点）
互补，本脚本测的是 Python -> ctypes -> C 的完整绑定路径，并核对任务书
关于“每条串只带一次封送 / 每批转了多少”的批量形态：

  1. 1000..1,000,000 每一档端到端 min-of-N，预算见 upper_store.py；
  2. 正确性：每档结果与 str.upper() 逐字符一致；
  3. 批量 A/B：同一批串，一次 upper_batch（一次 C 调用）对比
     逐条 perf3.upper（每串一次 C 调用 + 一次 encode/decode）；
  4. 封送计数：monkeypatch 计数证明整批只发起 1 次 C 批量调用；
     AST 证明 upper_batch 源码里每条串只有一个编码点；
  5. 证据写 artifacts/upper_py_evidence.json，档位同时落 SQLite
     artifacts/upper_bench.db 的 bench_tier 基准表。

退出码非 0 表示有门未过。用 `python3 -I bench/bench_upper_accept.py` 运行。
"""
import ast
import json
import os
import platform
import sys
import time

_HERE = os.path.dirname(os.path.abspath(__file__))
_ROOT = os.path.dirname(_HERE)
sys.path.insert(0, os.path.join(_ROOT, "python"))

import perf3  # noqa: E402
import upper_store as us  # noqa: E402

ART = os.path.join(_ROOT, "artifacts")
EVIDENCE = os.path.join(ART, "upper_py_evidence.json")
C_JSON = os.path.join(ART, "upper_acceptance.json")


def min_ns(fn, reps, warm=20):
    for _ in range(warm):
        fn()
    best = 1 << 62
    for _ in range(reps):
        t0 = time.perf_counter_ns()
        fn()
        dt = time.perf_counter_ns() - t0
        if dt < best:
            best = dt
    return best


def ast_count_encoding_sites(func):
    """统计函数源码中 str->原生缓冲的编码点与 decode 点数量（AST，不含注释）。"""
    tree = ast.parse(inspect_getsource(func))
    encode_sites = decode_sites = 0
    for node in ast.walk(tree):
        if isinstance(node, ast.Call):
            if isinstance(node.func, ast.Name) and node.func.id == "bytearray":
                # bytearray(s, "ascii") 即一次 str -> 字节缓冲编码
                if len(node.args) >= 2:
                    encode_sites += 1
            if isinstance(node.func, ast.Attribute) and node.func.attr == "decode":
                decode_sites += 1
    return encode_sites, decode_sites


def inspect_getsource(func):
    import inspect
    return inspect.getsource(func)


def main():
    os.makedirs(ART, exist_ok=True)
    print("=" * 92)
    print(f"p3_upper Python/ctypes 验收  kernel={perf3.upper_core()} "
          f"python={platform.python_version()} machine={platform.machine()}")
    print("=" * 92)

    # ---- 1. 全档位矩阵（同时写 SQLite 基准表） ----
    run_id, rows = us.run_matrix(us.DEFAULT_DB, write=True)
    print(f"run_id={run_id}  db={us.DEFAULT_DB}")
    print(f"{'n':>8} {'best us':>10} {'med us':>10} {'ns/char':>9} "
          f"{'GB/s':>7} {'limit us':>10} {'correct':>8} {'gate':>6}")
    all_ok = True
    for r in rows:
        ok = r["pass"]
        all_ok &= ok
        print(f"{r['n']:>8} {r['best_ns']/1e3:>10.3f} {r['median_ns']/1e3:>10.3f} "
              f"{r['ns_per_char']:>9.4f} {r['gbps']:>7.2f} {r['limit_ns']/1e3:>10.3f} "
              f"{str(r['correct']):>8} {'PASS' if ok else 'FAIL':>6}")

    # ---- 2. 批量 vs 逐条（同语料、同内核；封送/调用次数对比） ----
    print("\n--- 批量形态 A/B（100 条 x 1200 字符 = 120,000 字符）---")
    k, L = 100, 1200
    batch = [us.corpus(L, seed=1000 + i) for i in range(k)]
    expect = [s.upper() for s in batch]

    batch_best = min_ns(lambda: perf3.upper_batch(batch), reps=100)
    batch_out = perf3.upper_batch(batch)
    batch_correct = batch_out == expect

    def one_by_one():
        return [perf3.upper(s) for s in batch]

    single_best = min_ns(one_by_one, reps=20)
    single_correct = one_by_one() == expect

    # 一次大批次：1000 条 x 1000 = 1,000,000 字符
    big = [us.corpus(1000, seed=5000 + i) for i in range(1000)]
    big_best = min_ns(lambda: perf3.upper_batch(big), reps=10)
    big_correct = perf3.upper_batch(big) == [s.upper() for s in big]

    print(f"  upper_batch  100x1200 : best {batch_best/1e3:9.3f} us "
          f"({batch_best/120000:.3f} ns/char) correct={batch_correct}")
    print(f"  逐条 upper   100x1200 : best {single_best/1e3:9.3f} us "
          f"({single_best/120000:.3f} ns/char) correct={single_correct}")
    print(f"  批量/逐条 加速比      : {single_best/batch_best:6.2f}x "
          f"（省掉 {k-1} 次 C 边界调用与重复绑定开销）")
    print(f"  upper_batch  1000x1000=1M chars: best {big_best/1e3:9.3f} us "
          f"correct={big_correct}")

    # ---- 3. 封送/调用计数 ----
    perf3.upper_stats_reset()
    orig_batch = perf3._U_BATCH

    class CallCounter:
        def __init__(self, orig):
            self.orig = orig
            self.calls = 0

        def __call__(self, *args):
            self.calls += 1
            return self.orig(*args)

    counter = CallCounter(orig_batch)
    perf3._U_BATCH = counter
    try:
        probe = ["alpha", "BETA", "Mix_123", "", "z" * 1200]
        got = perf3.upper_batch(probe)
    finally:
        perf3._U_BATCH = orig_batch
    stats = perf3.upper_stats()
    call_count_ok = (counter.calls == 1 and
                     got == [s.upper() for s in probe] and
                     stats["batch_calls"] == 1 and
                     stats["strings"] == len(probe) and
                     stats["chars"] == sum(len(s) for s in probe))
    enc_sites, dec_sites = ast_count_encoding_sites(perf3.upper_batch)
    upper_enc, upper_dec = ast_count_encoding_sites(perf3.upper)
    ast_ok = enc_sites == 1 and upper_enc == 1 and upper_dec == 1
    print(f"\n封送核对: 整批 C 调用次数={counter.calls}（要求 1）；"
          f"账本={stats}")
    print(f"AST 编码点 upper_batch={enc_sites}（每串一个编码点）、"
          f"upper 编码/解码点={upper_enc}/{upper_dec}")
    print(f"  -> {'PASS' if call_count_ok else 'FAIL'} 调用/账本；"
          f"{'PASS' if ast_ok else 'FAIL'} 编码结构")

    # ---- 4. 汇总 C 硬门限证据（若已 make test 生成） ----
    c_summary = None
    if os.path.exists(C_JSON):
        with open(C_JSON, encoding="utf-8") as f:
            c_summary = json.load(f)
        print(f"\nC 硬门限证据 {C_JSON}: overall={c_summary.get('overall')} "
              f"kernel={c_summary.get('kernel')} "
              f"anchor1200 best={c_summary.get('anchor_1200_best_ns'):.1f}ns "
              f"speedup={c_summary.get('speedup_vs_task_baseline'):.1f}x")
    else:
        print(f"\n[信息] 未找到 {C_JSON}；运行 `make test` 生成 C 硬门限证据。")

    gates_ok = all_ok and batch_correct and single_correct and big_correct \
        and call_count_ok and ast_ok
    # C 硬门限证据若存在，其 OVERALL 必须为 PASS（200ns/800us/20x 权威门）
    c_gate_ok = True
    if c_summary is not None and c_summary.get("overall") != "PASS":
        c_gate_ok = False
        gates_ok = False
    evidence = {
        "tool": "bench/bench_upper_accept.py",
        "run_id": run_id,
        "kernel": perf3.upper_core(),
        "environment": {
            "python": platform.python_version(),
            "machine": platform.machine(),
            "platform": platform.platform(),
        },
        "tier_rows": rows,
        "batch_ab": {
            "k": k, "length": L, "total_chars": k * L,
            "batch_best_ns": batch_best,
            "one_by_one_best_ns": single_best,
            "batch_vs_onebyone_speedup": single_best / batch_best,
            "batch_correct": batch_correct,
            "one_by_one_correct": single_correct,
        },
        "big_batch_1m": {"strings": 1000, "chars": 1_000_000,
                         "best_ns": big_best, "correct": big_correct},
        "marshal": {
            "c_batch_calls": counter.calls,
            "stats": stats,
            "ast_batch_encode_sites": enc_sites,
            "ast_upper_encode_sites": upper_enc,
            "ast_upper_decode_sites": upper_dec,
            "ok": call_count_ok and ast_ok,
        },
        "c_gate_summary": (None if c_summary is None else {
            "overall": c_summary.get("overall"),
            "anchor_1200_best_ns": c_summary.get("anchor_1200_best_ns"),
            "speedup_vs_task_baseline": c_summary.get(
                "speedup_vs_task_baseline"),
            "rows": c_summary.get("rows"),
        }),
        "overall": "PASS" if gates_ok else "FAIL",
    }
    with open(EVIDENCE, "w", encoding="utf-8") as f:
        json.dump(evidence, f, ensure_ascii=False, indent=2)
    print(f"\n证据已写 {EVIDENCE}；基准表已写 {us.DEFAULT_DB}")
    print("Python 验收:", "ALL PASS" if gates_ok else "SOME FAILURE")
    return 0 if gates_ok else 1


if __name__ == "__main__":
    sys.exit(main())
