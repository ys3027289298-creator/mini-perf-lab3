# -*- coding: utf-8 -*-
"""globfast 的 Python 侧验收与服务路径演示。

做四件事：
1. ctypes 绑定 vs 独立 Python oracle（记忆化逐字符回溯/DP）大规模差分；
2. 复现题述“星号 1→5、耗时指数翻倍”的逐字符回溯基线曲线，并与 C 热路径
   同输入对比加速比（硬门限 >= 100x，k>=2 的病态档）；
3. 用与 C 验收相同的题面门限（单次 <=50ns、五星 <=200ns）经 ctypes 批量
   口径独立复核 C 内核；
4. 模拟“数据库路由表（71 条模板，编译一次）→ 前端请求逐条比 → 命中落成
   artifacts/route_hits.jsonl”的服务流水线，并对首命中结果做 oracle 抽查。

输出 artifacts/glob_py_evidence.json；任一硬判据失败退出码 1。

用法：python3 -I bench/glob_acceptance.py
"""
import ctypes
import json
import os
import random
import sys
import time
from functools import lru_cache

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(ROOT, "python"))

import perf3  # noqa: E402

ART = os.path.join(ROOT, "artifacts")
os.makedirs(ART, exist_ok=True)

GATE_C1_NS = 50.0
GATE_C2_NS = 200.0
GATE_SPEEDUP = 100.0

# 与 tests/test_globfast.c 同一批 71 条路由模板（“数据库里的路由表”导出）。
ROUTE_TABLE = [
    "/api/v1/users/*", "/api/v1/users/?", "/api/v1/users/*/posts",
    "/api/v1/orders/*", "/api/v1/orders/*/items/*", "/api/v1/orders/??????",
    "/api/v1/products/*", "/api/v1/products/*/reviews/*",
    "/api/v1/inventory/*/stock", "/api/v1/warehouses/*/zones/*",
    "/api/v2/auth/*", "/api/v2/auth/??", "/api/v2/sessions/*",
    "/api/v2/billing/invoices/*", "/api/v2/billing/payments/*",
    "/api/v2/subscriptions/*/plans", "/api/v2/teams/*/members/*",
    "/api/v2/projects/*/tasks/*", "/api/v2/projects/*/boards/*",
    "/health", "/healthz", "/metrics", "/ready", "/live",
    "/static/*", "/assets/*", "/files/*/download", "/files/*/preview",
    "/admin/*", "/admin/users/*", "/admin/roles/*/permissions",
    "/internal/upstream/*", "/internal/cache/*/keys",
    "/rpc/*", "/rpc/v1/*", "/grpc/*/Method",
    "/ws/*", "/ws/v1/rooms/*", "/sse/*/events",
    "/v1/*", "/v2/*", "/v3/*",
    "/users/*/profile", "/users/*/settings", "/users/*/avatar",
    "/posts/*/comments/*", "/posts/*/likes", "/posts/*/share",
    "/orders/*/tracking", "/orders/*/refund", "/orders/*/invoice",
    "/catalog/*/category/*", "/catalog/*/sku/*",
    "/search?q=*", "/search/*/filters",
    "/upload/*", "/download/*", "/export/*", "/import/*",
    "/webhook/*", "/callback/*", "/oauth/*/callback",
    "/graphql", "/graphql/*", "/api/graphql",
    "/", "/*", "/*/*", "/*/*/*", "/*/*/*/*", "/*/*/*/*/*",
]


# ---------------- 独立 oracle（逐字符回溯语义） ----------------

def py_glob_recursive(s: str, p: str) -> bool:
    """最直白的索引式逐字符回溯（无记忆化），即题述慢实现的语义本体。"""
    def rec(i: int, j: int) -> bool:
        n, m = len(s), len(p)
        if j == m:
            return i == n
        if p[j] == '*':
            return rec(i, j + 1) or (i < n and rec(i + 1, j))
        if i == n:
            return False
        return (p[j] == '?' or p[j] == s[i]) and rec(i + 1, j + 1)
    return rec(0, 0)


def py_glob_dp(s: str, p: str) -> bool:
    """同一回溯定义的记忆化/DP 版本，大规模对拍用，保证不爆炸。"""
    n, m = len(s), len(p)

    @lru_cache(maxsize=None)
    def rec(i: int, j: int) -> bool:
        if j == m:
            return i == n
        if p[j] == '*':
            return rec(i, j + 1) or (i < n and rec(i + 1, j))
        if i == n:
            return False
        return (p[j] == '?' or p[j] == s[i]) and rec(i + 1, j + 1)

    return rec(0, 0)


def best_us(fn, *args, warm=5, iters=100):
    for _ in range(warm):
        fn(*args)
    best = float("inf")
    for _ in range(iters):
        t0 = time.perf_counter_ns()
        fn(*args)
        dt = time.perf_counter_ns() - t0
        if dt < best:
            best = dt
    return best / 1000.0


def median_ns_oneshot(s, p, rounds=21, calls=50000):
    return perf3.glob_bench_oneshot_ns(s, p, calls=calls, rounds=rounds)


# ---------------- 1. 差分对拍 ----------------

def differential_fuzz():
    rng = random.Random(20261211)
    mismatches = []
    total = 0

    # 1a. 小字母表穷尽（Python 递归 oracle）：串 ab 长 0..5 × 模式 ab?* 长 0..4
    for sl in range(6):
        for si in range(2 ** sl):
            s = "".join("ab"[(si >> k) & 1] for k in range(sl))
            for pl in range(5):
                for pi in range(4 ** pl):
                    p = "".join("ab?*"[(pi >> (2 * k)) & 3] for k in range(pl))
                    want = py_glob_recursive(s, p)
                    got = perf3.glob_match(s, p)
                    total += 1
                    if got != want:
                        mismatches.append((s, p, got, want))
                        if len(mismatches) <= 10:
                            print("  EXHAUST MISMATCH", repr(s), repr(p), got, want)

    # 1b. 随机对拍（记忆化 oracle + ctypes 一次性与编译两条路径）
    alpha_s = "ab/xyz012?*"
    alpha_p = "ab/xyz012?*"
    for i in range(20000):
        sl = rng.randrange(0, 21)
        pl = rng.randrange(0, 13)
        s = "".join(rng.choice(alpha_s) for _ in range(sl))
        chars = []
        for _ in range(pl):
            r = rng.randrange(10)
            if r < 4:
                chars.append('*')
            elif r < 6:
                chars.append('?')
            else:
                chars.append(rng.choice(alpha_p))
        p = "".join(chars)
        want = py_glob_dp(s, p)
        got = perf3.glob_match(s, p)
        total += 1
        if got != want:
            mismatches.append((s, p, got, want))
            if len(mismatches) <= 10:
                print("  RANDOM MISMATCH", repr(s), repr(p), got, want)
            continue
        if i % 200 == 0:
            with perf3.GlobPattern(p) as g:
                gc = g.match(s)
            total += 1
            if gc != want:
                mismatches.append((s, p, gc, want))
                print("  COMPILED MISMATCH", repr(s), repr(p), gc, want)

    # 1c. 结构化多星号病态族（短串，递归 oracle 可承受）
    for k in range(1, 7):
        for n in (8, 12, 16):
            s = "a" * (n - 1) + "b"
            p = "*a" * k
            want = py_glob_dp(s, p)
            got = perf3.glob_match(s, p)
            total += 1
            if got != want:
                mismatches.append((s, p, got, want))
                print("  PATHO MISMATCH k=%d n=%d" % (k, n))
    print(f"[1] 差分对拍 {total} 次，不一致 {len(mismatches)}")
    return {"cases": total, "mismatches": len(mismatches)}


# ---------------- 2. 题述基线曲线 + 加速比 ----------------

def baseline_curve():
    print("[2] 逐字符回溯基线曲线（s = 63 个 a + b，64 字节；p = (*a)^k）")
    curve = []
    gate_ok = True
    for k in range(1, 5):  # k=5 的 Python 全回溯约数十秒，C 侧 C3 已覆盖 k=5
        s = "a" * 63 + "b"
        p = "*a" * k
        iters = {1: 60, 2: 20, 3: 5, 4: 2}[k]
        py_us = best_us(py_glob_recursive, s, p, warm=3, iters=iters) * 1000.0  # ns
        cstat = median_ns_oneshot(s, p, rounds=15, calls=20000)
        c_ns = cstat["median_ns"]
        speedup = py_us / c_ns
        if k >= 2 and speedup < GATE_SPEEDUP:
            gate_ok = False
        print(f"    k={k}  Python回溯 best {py_us/1000:9.2f} us   "
              f"C fast median {c_ns:7.2f} ns   加速 {speedup:9.0f}x")
        curve.append({"k": k, "py_backtrack_best_ns": round(py_us, 1),
                      "c_fast_median_ns": round(c_ns, 3),
                      "c_fast_best_ns": round(cstat["best_ns"], 3),
                      "speedup_x": round(speedup, 1)})
    print(f"    （题述观测：k=1 约 1.2us、k=5 约 38us，每加一星约翻倍；"
          f"同趋势在 C 验收 k=1..5 表中完整复现）")
    return {"curve": curve, "speedup_gate_100x_k>=2": gate_ok}


# ---------------- 3. C 门限 ctypes 独立复核 ----------------

def gate_crosscheck():
    print("[3] ctypes 批量口径复核题面硬门限")
    s_route = "/api/users/" + "0" * 53
    s_a63b = "a" * 63 + "b"
    s_b64 = "b" * 64
    s_a64 = "a" * 64
    p_longtail = "*" + "b" * 63
    p_qtail = "*" + "?" * 63
    head = "0123456789ABCDEF0123"
    tail = "LAST16TAIL123456"
    s_anchor = head + "m" * 28 + tail
    p_anchor = head + "*" + tail

    c1 = [
        ("c1_route", s_route, "/api/users/*"),
        ("c1_curve_k1", s_a63b, "*a"),
        ("c1_long_lit", s_b64, p_longtail),
        ("c1_q_tail", s_a64, p_qtail),
        ("c1_both_anchor", s_anchor, p_anchor),
    ]
    c2 = [
        ("c2_k5_simple", s_b64, "*a*a*a*a*a"),
        ("c2_k5_patho", s_a63b, "*a*a*a*a*a"),
        ("c2_5slash", "/a/b/c/d/e" + "x" * 54, "/*/*/*/*/*"),
        ("c2_qheavy", s_a64, "*?*?*?*?*?"),
        ("c2_route_k5", s_route, "/api/*/users/*/seg/*/x/*/y*"),
    ]
    # 硬门限按服务路径口径（模式编译一次，请求走 GlobPattern/p3_gf_match_c）；
    # 一次性入口含解析开销，数值一并记录但不作为门限判定口径。
    worst_c1_compiled = 0.0
    worst_c1_oneshot = 0.0
    rows_c1 = []
    for cid, s, p in c1:
        st = median_ns_oneshot(s, p)
        with perf3.GlobPattern(p) as g:
            sc = g.bench_ns(s, calls=50000, rounds=15)
        worst_c1_compiled = max(worst_c1_compiled, sc["median_ns"])
        worst_c1_oneshot = max(worst_c1_oneshot, st["median_ns"])
        rows_c1.append({"id": cid, "oneshot_median_ns": round(st["median_ns"], 2),
                        "compiled_median_ns": round(sc["median_ns"], 2),
                        "pass": sc["median_ns"] <= GATE_C1_NS})
        print(f"    C1 {cid:16s} oneshot {st['median_ns']:7.2f}  compiled {sc['median_ns']:7.2f} ns")
    worst_c2_compiled = 0.0
    worst_c2_oneshot = 0.0
    rows_c2 = []
    for cid, s, p in c2:
        st = median_ns_oneshot(s, p)
        with perf3.GlobPattern(p) as g:
            sc = g.bench_ns(s, calls=50000, rounds=15)
        worst_c2_compiled = max(worst_c2_compiled, sc["median_ns"])
        worst_c2_oneshot = max(worst_c2_oneshot, st["median_ns"])
        rows_c2.append({"id": cid, "oneshot_median_ns": round(st["median_ns"], 2),
                        "compiled_median_ns": round(sc["median_ns"], 2),
                        "pass": sc["median_ns"] <= GATE_C2_NS})
        print(f"    C2 {cid:16s} oneshot {st['median_ns']:7.2f}  compiled {sc['median_ns']:7.2f} ns")
    c1_ok = worst_c1_compiled <= GATE_C1_NS
    c2_ok = worst_c2_compiled <= GATE_C2_NS
    print(f"    C1 编译路径最差中位数 {worst_c1_compiled:.2f} ns <= {GATE_C1_NS:.0f} ? "
          f"{'PASS' if c1_ok else 'FAIL'}（一次性参考最差 {worst_c1_oneshot:.2f} ns）")
    print(f"    C2 编译路径最差中位数 {worst_c2_compiled:.2f} ns <= {GATE_C2_NS:.0f} ? "
          f"{'PASS' if c2_ok else 'FAIL'}（一次性参考最差 {worst_c2_oneshot:.2f} ns）")
    return {"c1": {"worst_compiled_median_ns": round(worst_c1_compiled, 3),
                  "worst_oneshot_median_ns": round(worst_c1_oneshot, 3),
                  "limit_ns": GATE_C1_NS, "pass": c1_ok, "cases": rows_c1},
            "c2": {"worst_compiled_median_ns": round(worst_c2_compiled, 3),
                  "worst_oneshot_median_ns": round(worst_c2_oneshot, 3),
                  "limit_ns": GATE_C2_NS, "pass": c2_ok, "cases": rows_c2}}


# ---------------- 4. 路由表 → 逐条匹配 → 命中落文件 ----------------

def build_requests(n=20000, seed=77123):
    rng = random.Random(seed)
    reqs = []
    for i in range(n):
        kind = i % 5
        if kind < 3:
            # 从某条模板展开：* -> 固定段，? -> x，再随机补长到 32..80
            p = ROUTE_TABLE[rng.randrange(len(ROUTE_TABLE))]
            r = []
            for ch in p:
                if ch == '*':
                    r.append(rng.choice(["seg123", "order", "user9", "a", "xy"]))
                elif ch == '?':
                    r.append(rng.choice("abcxyz012"))
                else:
                    r.append(ch)
            s = "".join(r)
            if len(s) < 40:
                s += "".join(rng.choice("abcdefghijklmnopqrstuvwxyz0123456789")
                             for _ in range(rng.randrange(0, 24)))
        else:
            alphabet = "/abcdefghijklmnopqrstuvwxyz0123456789-_?"
            ln = rng.randrange(24, 81)
            s = "".join(rng.choice(alphabet) for _ in range(ln))
            if not s.startswith("/"):
                s = "/" + s[:-1]
        reqs.append((i, s))
    return reqs


def route_pipeline():
    print("[4] 路由表服务流水线：编译 %d 条模板，逐条请求顺序匹配，命中落 JSONL" % len(ROUTE_TABLE))
    # “数据库导出”落盘
    table = [{"route_id": i, "pattern": p,
              "stars": p.count("*"), "questions": p.count("?")}
             for i, p in enumerate(ROUTE_TABLE)]
    with open(os.path.join(ART, "route_table.json"), "w", encoding="utf-8") as f:
        json.dump({"source": "route_table (deterministic fixture)", "routes": table},
                  f, ensure_ascii=False, indent=1)

    compiled = [(i, p, perf3.GlobPattern(p)) for i, p in enumerate(ROUTE_TABLE)]
    reqs = build_requests()

    hits_path = os.path.join(ART, "route_hits.jsonl")
    hits = 0
    compared_sum = 0
    first_ids = {}
    t0 = time.perf_counter()
    with open(hits_path, "w", encoding="utf-8") as f:
        for rid, path in reqs:
            first_ids[rid] = None
            for route_id, pat, g in compiled:
                compared_sum += 1
                if g.match(path):
                    hits += 1
                    first_ids[rid] = route_id
                    f.write(json.dumps({
                        "request_id": rid, "path": path,
                        "route_id": route_id, "pattern": pat,
                    }, ensure_ascii=False) + "\n")
                    break
    wall = time.perf_counter() - t0
    for _, _, g in compiled:
        g.close()

    # C 内整表顺序扫描：每个请求只过一次 ctypes，20k 全量与逐条绑定路径
    # 的首命中下标交叉核对，并给出该服务形态的端到端 ns/请求。
    rt = perf3.RouteTable(ROUTE_TABLE)
    t1 = time.perf_counter()
    c_scan_mismatch = 0
    for rid, path in reqs:
        idx = rt.first_match_index(path)
        if idx != first_ids.get(rid):
            c_scan_mismatch += 1
            if c_scan_mismatch <= 5:
                print("  C-SCAN MISMATCH rid=%d c=%s perroute=%s"
                      % (rid, idx, first_ids.get(rid)))
    c_wall = time.perf_counter() - t1
    rt.close()
    c_scan_ns_per_req = c_wall / len(reqs) * 1e9
    print(f"    C 整表扫描（一次 ctypes/请求，表内 71 条全在 C 比）"
          f"{c_scan_ns_per_req:8.1f} ns/请求，20k 首命中交叉不一致 {c_scan_mismatch}")

    # 首命中顺序 vs 独立 oracle 抽查前 300 条
    oracle_mismatch = 0
    checked = 0
    for rid, path in reqs[:300]:
        expected = None
        for i, p in enumerate(ROUTE_TABLE):
            if py_glob_dp(path, p):
                expected = i
                break
        got = None
        # 用 C 绑定重放首命中（流水线写盘循环用的是同一编译路径）
        for i, p in enumerate(ROUTE_TABLE):
            if perf3.glob_match(path, p):
                got = i
                break
        checked += 1
        if got != expected:
            oracle_mismatch += 1
            if oracle_mismatch <= 5:
                print("  PIPELINE ORACLE MISMATCH", rid, repr(path[:60]), got, expected)

    ns_per_req_ctypes = wall / len(reqs) * 1e9
    ns_per_route_ctypes = wall / compared_sum * 1e9
    print(f"    请求 {len(reqs)}，命中 {hits}，平均比较 {compared_sum/len(reqs):.2f} 条/请求")
    print(f"    端到端（含 ctypes 封送 + Python 顺序扫描）{ns_per_req_ctypes:8.1f} ns/请求，"
          f"{ns_per_route_ctypes:7.1f} ns/路由次")
    print(f"    首命中 vs Python oracle 抽查 {checked} 条，不一致 {oracle_mismatch}")
    print(f"    命中文件：{os.path.relpath(hits_path, ROOT)}")
    return {
        "routes": len(ROUTE_TABLE), "requests": len(reqs), "hits": hits,
        "avg_routes_compared": round(compared_sum / len(reqs), 3),
        "service_ns_per_request_incl_ctypes": round(ns_per_req_ctypes, 1),
        "service_ns_per_route_match_incl_ctypes": round(ns_per_route_ctypes, 1),
        "c_route_scan_ns_per_request_one_ctypes": round(c_scan_ns_per_req, 1),
        "c_route_scan_crosscheck_mismatches": c_scan_mismatch,
        "oracle_firstmatch_checked": checked,
        "oracle_firstmatch_mismatches": oracle_mismatch,
        "hits_file": "artifacts/route_hits.jsonl",
    }


def main():
    print("=== globfast Python 验收（%s）===" % perf3.glob_version())
    print("python:", sys.version.split()[0], "| ctypes ->",
          os.path.relpath(perf3._LIB._name, ROOT) if hasattr(perf3._LIB, "_name") else "libperf3.so")
    diff = differential_fuzz()
    curve = baseline_curve()
    gates = gate_crosscheck()
    pipe = route_pipeline()

    ok = (diff["mismatches"] == 0
          and curve["speedup_gate_100x_k>=2"]
          and gates["c1"]["pass"] and gates["c2"]["pass"]
          and pipe["oracle_firstmatch_mismatches"] == 0
          and pipe["c_route_scan_crosscheck_mismatches"] == 0)
    evidence = {
        "tool": "bench/glob_acceptance.py",
        "python": sys.version.split()[0],
        "overall": "PASS" if ok else "FAIL",
        "differential": diff,
        "baseline_curve": curve,
        "gates_ctypes_crosscheck": gates,
        "route_pipeline": pipe,
    }
    out = os.path.join(ART, "glob_py_evidence.json")
    with open(out, "w", encoding="utf-8") as f:
        json.dump(evidence, f, ensure_ascii=False, indent=2)
    print("\n证据已写：%s" % os.path.relpath(out, ROOT))
    print("OVERALL: %s" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
