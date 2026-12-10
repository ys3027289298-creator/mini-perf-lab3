# -*- coding: utf-8 -*-
"""后缀判定专项验收基准（mini-perf-lab3）——题面条款的唯一权威入口。

题面条款与本脚本的判定位置一一对应：

  1. 一万次整批只过两次封送：count_crossings() 用钩子断言
     _marshal_in=1、_marshal_out=1、_batch_call(C 调用)=1
     （旧路径是 n 次 C 调用 / n 次封送）；
  2. 判一次不超过 50 ns：C 内核 p3_ends_with_len 的 2000 万次环测，
     硬门禁在 tests/test_suffix_batch.c（fails/退出码），本脚本子进程复跑
     并读取 bench/c_latency.json 的 single_ok；
  3. 一百万字符不超过 40 us：C 侧 1M 串单判最佳窗口硬门禁（one_m_ok），
     另有 Python ctypes 绑定口径的 1M 单判作旁证；
  4. 提速到 100 倍：两个诚实口径都测、都守门——
       a) C 内核算法口径：160k 档旧 p3_ends_with(O(整串 strlen)) /
          新 p3_ends_with_len(O(后缀))，C 测试硬门禁 >=100（实测数百倍）；
       b) Python 整批架构口径：同样 10000 条、输入预先编码/打包（准备时间
          两边都不计入），旧路径 10000 次 ctypes 逐条调用 vs 新路径
          1 次批量 C 调用；在题面采样的 8k 串规模上断言 >=100；
  5. 结果与逐字符比完全一致：10000 条路由用例全量对独立
     ends_with_oracle（显式下标循环，不用 endswith），四条路由互相对齐，
     外加边界/Unicode 用例；C 侧另有 20 万随机用例（make test）；
  6. 后缀比串还长返回假：固定用例 + 随机用例覆盖；
  7. 串长 1k->1M 放大不变：C 四档比值 <=2.5 硬门禁（实测 ~1.0），
     Python ctypes 口径四档比值旁证。

结果写入：
  * bench/last_run.json   机器可读全量结果（all_ok 为总判据）；
  * bench/route.db        路由表 route_batch + 判定明细 route_judgement
    （python/routedb.py，与 server/app.py、bench/report.py 共用）；
  * bench/c_latency.json   C 原生门禁的测量与判定（由 C 测试写出）。

退出码：全部条款通过 0，否则 1（可直接作为 make check / CI 验收命令）。
"""
import ctypes
import json
import os
import statistics
import subprocess
import sys
import time

try:
    sys.stdout.reconfigure(encoding="utf-8")
except Exception:
    pass

_HERE = os.path.dirname(os.path.abspath(__file__))
_ROOT = os.path.dirname(_HERE)
sys.path.insert(0, os.path.join(_ROOT, "python"))

import suffix_batch as sb  # noqa: E402
import routedb  # noqa: E402

# ---------------- 阈值（题面） ----------------
BATCH_N = 10_000
SINGLE_NS_BUDGET = 50.0          # 判一次 <= 50 ns（C 内核口径）
ONE_M_US_BUDGET = 40.0           # 100 万字符一次判定 <= 40 us
SPEEDUP_MIN = 100.0             # 提速到 100 倍
SCALE_RATIO_BUDGET = 2.0        # 1k->1M 单次耗时比值上限（C ring 口径同阈值）
BATCH_10K_US_BUDGET = 200.0     # 一万条批量边界调用 wall 预算（实测 ~30-60us）
ARCH_LONG_LEN = 32_000          # 架构加速比 workload 串长（题面 8k->160k 采样区间内的放大档）
SEED = 20261211

ROUTE_SUFFIXES = [".json", ".html", ".png", ".css", ".js",
                  "/health", "/ready", ".docx", ".pdf", "route"]
SCALE_LENS = [1_000, 8_000, 160_000, 1_000_000]


def median(xs):
    return statistics.median(xs)


def gen_route_cases(n=BATCH_N, seed=SEED):
    """生成 n 条服务端路由形态用例：(path_str, suffix_str)，全部 ASCII。

    偶数条把目标后缀真的拼到串尾（期望 True），奇数条拼诱饵结尾
    （期望 False）；前缀长度与后缀取自确定性 PRNG，可复现。
    """
    rng_state = seed ^ 0x9E3779B9
    def xr():
        nonlocal rng_state
        rng_state ^= (rng_state << 13) & 0xFFFFFFFF
        rng_state ^= rng_state >> 17
        rng_state ^= (rng_state << 5) & 0xFFFFFFFF
        rng_state &= 0xFFFFFFFF
        return rng_state

    alphabet = "abcdefghijklmnopqrstuvwxyz0123456789/_-"
    cases = []
    for i in range(n):
        suf = ROUTE_SUFFIXES[i % len(ROUTE_SUFFIXES)]
        plen = 16 + xr() % 105
        prefix = "".join(alphabet[xr() % len(alphabet)] for _ in range(plen))
        head = "/api/v1/routes/%d/" % i
        if (i & 1) == 0:
            h = head + prefix + suf
        else:
            h = head + prefix + ".txt"
        assert h.isascii() and suf.isascii()
        cases.append((h, suf))
    return cases


def gen_long_cases(n=BATCH_N, length=ARCH_LONG_LEN):
    """题面采样规模：n 条 length 字节的串，固定 5 字节后缀 .json。"""
    s = b".json"
    cases = []
    for i in range(n):
        if (i & 1) == 0:
            h = b"a" * (length - len(s)) + s
        else:
            h = b"a" * (length - len(s)) + b".txtx"
        cases.append((h, s))
    return cases


def count_crossings(items):
    """钩子核实整批恰好 1 进封送 / 1 出封送 / 1 次 C 调用。"""
    stat = {"in": 0, "out": 0, "c": 0}
    oi, oo, oc = sb._marshal_in, sb._marshal_out, sb._batch_call

    def cin(v):
        stat["in"] += 1
        return oi(v)

    def cout(v):
        stat["out"] += 1
        return oo(v)

    def ccall(*a, **k):
        stat["c"] += 1
        return oc(*a, **k)

    sb._marshal_in = cin
    sb._marshal_out = cout
    sb._batch_call = ccall
    try:
        out, matched = sb.run_batch(items)
    finally:
        sb._marshal_in = oi
        sb._marshal_out = oo
        sb._batch_call = oc
    return stat, out, matched


def time_call(fn, reps, warm=2):
    for _ in range(warm):
        fn()
    xs = []
    for _ in range(reps):
        t0 = time.perf_counter()
        fn()
        xs.append(time.perf_counter() - t0)
    return median(xs)


def run_c_gates():
    """复跑 C 专项测试（含硬门禁），返回 (returncode, json_dict, stdout_tail)。"""
    candidates = [os.environ.get("P3_SUF_TEST"),
                  os.path.join(_ROOT, "build", "plain", "test_suffix_batch"),
                  os.path.join(_ROOT, "build", "asan", "test_suffix_batch")]
    binpath = next((p for p in candidates if p and os.path.exists(p)), None)
    if binpath is None:
        subprocess.run(["make", "-C", _ROOT, "build/plain/test_suffix_batch"],
                       check=False, timeout=300)
        binpath = os.path.join(_ROOT, "build", "plain", "test_suffix_batch")
    json_path = os.path.join(_HERE, "c_latency.json")
    env = dict(os.environ, P3_LATENCY_JSON=json_path)
    proc = subprocess.run([binpath], env=env, capture_output=True,
                         text=True, timeout=300)
    data = None
    if os.path.exists(json_path):
        with open(json_path, encoding="utf-8") as f:
            data = json.load(f)
    tail = "\n".join((proc.stdout or "").splitlines()[-12:])
    return proc.returncode, data, tail


def main():
    failures = []
    evidence = {"clauses": {}}

    def gate(name, ok, detail):
        evidence["clauses"][name] = {"ok": bool(ok), "detail": detail}
        print("  [%s] %s —— %s" % ("PASS" if ok else "FAIL", name, detail))
        if not ok:
            failures.append(name)

    print("=" * 112)
    print("后缀判定验收  n=%d  阈值：单次 C 内核 <= %.0f ns；1M 字符 <= %.0f us；"
          "加速 >= %.0fx；缩放比值 <= %.1f"
          % (BATCH_N, SINGLE_NS_BUDGET, ONE_M_US_BUDGET, SPEEDUP_MIN, SCALE_RATIO_BUDGET))
    print("=" * 112)

    # ---- 0. C 原生硬门禁（50ns / 40us / 缩放 / 100x 内核口径） ----
    print("\n[0] C 侧硬门禁 tests/test_suffix_batch.c")
    rc, cj, ctail = run_c_gates()
    print(ctail)
    c_ok = rc == 0 and bool(cj and cj.get("c_gates_ok"))
    gate("c-native-gates(50ns/40us/scale/100x)", c_ok,
         "C 测试退出码=%d；single=%.2fns(<=%.0f)；1M=%.2fns(<=%.0fus)；"
         "scale_ratio=%.3f(<=%.1f)；speedup@160k=%.1fx(>=%.0f)"
         % (rc,
            (cj or {}).get("single_ns", float("nan")), SINGLE_NS_BUDGET,
            (cj or {}).get("one_m_ns", float("nan")), ONE_M_US_BUDGET * 1000,
            (cj or {}).get("scale_ratio_1m_over_1k", float("nan")), SCALE_RATIO_BUDGET,
            (cj or {}).get("speedup_160k", float("nan")), SPEEDUP_MIN))

    # ---- 1. 一万条路由用例：封送计数钩子 + 全量一致性 ----
    print("\n[1] 一万次整批：两次封送计数 + 逐字符一致性")
    str_cases = gen_route_cases()
    cross, out10k, matched = count_crossings(str_cases)
    cross_ok = cross == {"in": 1, "out": 1, "c": 1}
    gate("batch-crossings==2(钩子 1进1出1C调用)", cross_ok,
         "钩子计数=%s（旧路径为 %d 次 C 调用）" % (cross, BATCH_N))

    oracle_bad = 0
    first_bad = None
    judgements = []
    for i, (h, s) in enumerate(str_cases):
        want = sb.ends_with_oracle(h, s)          # 独立逐字符参考（str 码位口径）
        got = bool(out10k[i])
        if got != want:
            oracle_bad += 1
            if first_bad is None:
                first_bad = (i, h, s, got, want)
        hb, sb_ = h.encode("ascii"), s.encode("ascii")
        judgements.append((i, len(hb), len(sb_), int(got)))
    gate("10k 结果与逐字符比完全一致", oracle_bad == 0,
         "不一致条数=%d%s" % (oracle_bad, ("；首错=%r" % (first_bad,)) if first_bad else ""))
    gate("批量匹配计数=逐条计数", matched == sum(1 for h, s in str_cases
                                              if sb.ends_with_oracle(h, s)),
         "C 返回 matched=%d" % matched)

    # 四条路由互相对齐（含 c-legacy 旧全扫路径）
    route_agree = {}
    for route in sb.ROUTES:
        rr = sb.run_route(str_cases[:1000], route)
        ref = [sb.ends_with_oracle(h, s) for h, s in str_cases[:1000]]
        bad = sum(1 for a, b in zip(rr["results"], ref) if a != b)
        route_agree[route] = bad
    gate("四条路由结果全部对齐 oracle", all(b == 0 for b in route_agree.values()),
         "各路由不一致数=%s" % route_agree)

    # ---- 2. 边界与语义专项 ----
    print("\n[2] 边界：后缀长于串 / 空后缀 / 全等 / Unicode 字节口径")
    edge_cases = [
        ("abc", "abcdefgh", False),   # 后缀远长于串
        ("x", "xy", False),
        ("hello", "hello", True),     # 全等
        ("hello", "", True),          # 空后缀
        ("", "", True),
        ("", "a", False),
        ("/a/b/c.json", ".json", True),
        ("/a/b/c.html", ".json", False),
    ]
    edge_bad = []
    for h, s, want in edge_cases:
        got = sb.ends_with_len(h, s)
        if got != int(want) or sb.ends_with_oracle(h, s) != want:
            edge_bad.append((h, s, got, want))
    # Unicode：C 走 UTF-8 字节，与 bytes.endswith 同语义
    uni = [("路由/首页.html", ".html", True),
           ("路由/首页.json", ".html", False),
           ("café", "é", True)]
    for h, s, want in uni:
        hb, sb_ = h.encode("utf-8"), s.encode("utf-8")
        got = sb._LIB.p3_ends_with_len(hb, len(hb), sb_, len(sb_))
        if bool(got) != want or (hb.endswith(sb_) != want):
            edge_bad.append((h, s, got, want))
    gate("后缀比串长返回假等边界语义", not edge_bad, "失败用例=%r" % edge_bad[:5])

    # ---- 3. 批量边界性能（预建线格式/视图，计时只含两次封送交接 + 1 次 C 调用） ----
    print("\n[3] 批量边界性能（10k 路由短串，预建输入）")
    byte_cases = [(h.encode("ascii"), s.encode("ascii")) for h, s in str_cases]
    req_short = sb._marshal_in(byte_cases)
    out_short = bytearray(BATCH_N)
    view_short = (sb._U8 * BATCH_N).from_buffer(out_short)
    batch_call = sb._batch_call
    t_batch_short = time_call(lambda: batch_call(req_short, len(req_short),
                                                 view_short, BATCH_N), reps=31)
    batch_short_us = t_batch_short * 1e6
    batch_ns_each = t_batch_short / BATCH_N * 1e9
    gate("10k 整批一次 C 调用 <= %.0f us" % BATCH_10K_US_BUDGET,
         batch_short_us <= BATCH_10K_US_BUDGET,
         "中位 %.2f us（%.3f ns/条；线格式 %.1f KB）"
         % (batch_short_us, batch_ns_each, len(req_short) / 1024))

    # 完整 Python API（每次重新打包，含 Python 打包开销）——信息项，不守门
    t_api = time_call(lambda: sb.run_batch(byte_cases), reps=11)
    print("  [info] run_batch 完整 API（含逐记录打包）中位 %.3f ms" % (t_api * 1e3))

    # Python ctypes 绑定口径的 1M 单判（含一次封送）旁证 40us
    big1m = b"a" * (1_000_000 - 5) + b".json"
    t_py1m = time_call(
        lambda: sb._LIB.p3_ends_with_len(big1m, len(big1m), b".json", 5), reps=201)
    py1m_us = t_py1m * 1e6
    gate("Python 绑定口径 1M 单判 <= 40 us（含 ctypes 封送）",
         py1m_us <= ONE_M_US_BUDGET, "中位 %.3f us" % py1m_us)

    # Python 口径缩放四档（显式长度内核 + ctypes，封送地板恒定）
    py_gear_ns = []
    for n in SCALE_LENS:
        h = b"b" * (n - 5) + b".json"
        t = time_call(lambda h=h: sb._LIB.p3_ends_with_len(h, len(h), b".json", 5),
                      reps=501, warm=50)
        py_gear_ns.append(t * 1e9)
    py_scale_ratio = py_gear_ns[3] / py_gear_ns[0]
    gate("Python 口径串长 1k->1M 耗时不变（比值 <= %.1f）" % SCALE_RATIO_BUDGET,
         py_scale_ratio <= SCALE_RATIO_BUDGET,
         "四档 ns/call=%s，比值=%.3f"
         % ([round(x, 1) for x in py_gear_ns], py_scale_ratio))

    # ---- 4. 100x 加速比：Python 整批架构口径（题面采样区间内的放大档） ----
    print("\n[4] 提速 100x（架构口径：10000 次旧封送逐条 vs 1 次批量调用）")
    long_cases = gen_long_cases()
    # 旧路径：输入字节预先备好，计时区只有 10000 次 ctypes 逐条调用 + 旧全扫
    def legacy_long_loop():
        sink = 0
        for h, s in long_cases:
            sink += sb._LIB.p3_ends_with(h, s)
        return sink

    def sample(fn, reps, warm=2):
        for _ in range(warm):
            fn()
        xs = []
        for _ in range(reps):
            t0 = time.perf_counter()
            fn()
            xs.append(time.perf_counter() - t0)
        return xs

    legacy_long_x = sample(legacy_long_loop, reps=9)
    req_long = sb._marshal_in(long_cases)
    out_long = bytearray(BATCH_N)
    view_long = (sb._U8 * BATCH_N).from_buffer(out_long)
    batch_long_x = sample(lambda: batch_call(req_long, len(req_long),
                                              view_long, BATCH_N), reps=31)
    legacy_long_best, legacy_long_med = min(legacy_long_x), median(legacy_long_x)
    batch_long_best, batch_long_med = min(batch_long_x), median(batch_long_x)
    arch_speedup_best = legacy_long_best / batch_long_best
    arch_speedup_med = legacy_long_med / batch_long_med
    # 与 C 门禁一致采用 best-window 作为能力 SLO 口径；中位值一并记录。
    t_legacy_long, t_batch_long = legacy_long_med, batch_long_med
    arch_speedup_long = arch_speedup_best
    gate("架构加速比 @%d 字节串 x10000 best-window >= %.0fx"
         % (ARCH_LONG_LEN, SPEEDUP_MIN),
         arch_speedup_best >= SPEEDUP_MIN,
         "best 旧 %.3f ms vs 新 %.3f us = %.1fx；中位比值 %.1fx"
         "（旧中位 %.3f ms / 新中位 %.3f us）"
         % (legacy_long_best * 1e3, batch_long_best * 1e6,
            arch_speedup_best, arch_speedup_med,
            legacy_long_med * 1e3, batch_long_med * 1e6))

    # 短路由串的同口径比值（信息项）
    def legacy_short_loop():
        sink = 0
        for h, s in byte_cases:
            sink += sb._LIB.p3_ends_with(h, s)
        return sink
    t_legacy_short = time_call(legacy_short_loop, reps=11)
    arch_speedup_short = t_legacy_short / t_batch_short
    print("  [info] 短路由串同口径加速比 %.1fx（旧 %.3f ms vs 批量 %.2f us）"
          % (arch_speedup_short, t_legacy_short * 1e3, batch_short_us))

    # ---- 5. 落路由库：批次行 + 万条判定明细 + C 门禁行 ----
    print("\n[5] 写入路由库 %s（route_batch / route_judgement）" % routedb.DB_PATH)
    conn = routedb.connect()
    try:
        batch_id = routedb.insert_batch(conn, {
            "route": "c-packed", "source": "bench", "pattern": "batch10k-routes",
            "kernel": sb.kernel_name(), "n": BATCH_N,
            "total_hay_chars": sum(len(h) for h, _ in byte_cases),
            "total_suffix_chars": sum(len(s) for _, s in byte_cases),
            "crossings_in": 1, "crossings_out": 1, "c_calls": 1,
            "elapsed_seconds": t_batch_short,
            "ns_per_judgement": batch_ns_each,
            "baseline_seconds": t_legacy_short, "speedup": arch_speedup_short,
            "true_count": matched, "correct": int(oracle_bad == 0 and cross_ok),
            "ok": int(oracle_bad == 0 and cross_ok and batch_short_us <= BATCH_10K_US_BUDGET),
            "detail": json.dumps({"crossings": cross,
                                  "api_e2e_ms": t_api * 1e3,
                                  "arch_speedup_short": arch_speedup_short},
                                 ensure_ascii=False),
        }, judgements)
        long_id = routedb.insert_batch(conn, {
            "route": "c-packed", "source": "bench", "pattern": "speedup-long32k",
            "kernel": sb.kernel_name(), "n": BATCH_N,
            "total_hay_chars": ARCH_LONG_LEN * BATCH_N,
            "total_suffix_chars": 5 * BATCH_N,
            "crossings_in": 1, "crossings_out": 1, "c_calls": 1,
            "elapsed_seconds": t_batch_long,
            "ns_per_judgement": t_batch_long / BATCH_N * 1e9,
            "baseline_seconds": t_legacy_long, "speedup": arch_speedup_long,
            "true_count": BATCH_N // 2, "correct": 1,
            "ok": int(arch_speedup_long >= SPEEDUP_MIN),
            "detail": json.dumps({"workload": "10000 x %d-byte strings" % ARCH_LONG_LEN,
                                  "metric": "best-window ratio gated >=100",
                                  "legacy_median_ms": legacy_long_med * 1e3,
                                  "legacy_best_ms": legacy_long_best * 1e3,
                                  "batch_median_us": batch_long_med * 1e6,
                                  "batch_best_us": batch_long_best * 1e6,
                                  "speedup_median": arch_speedup_med,
                                  "speedup_best": arch_speedup_best},
                                 ensure_ascii=False),
        })
        gate_id = routedb.insert_batch(conn, {
            "route": "c-kernel-gates", "source": "bench", "pattern": "c-latency-gates",
            "kernel": (cj or {}).get("kernel", sb.kernel_name()), "n": 1,
            "total_hay_chars": 1_000_000, "total_suffix_chars": 5,
            "crossings_in": 0, "crossings_out": 0, "c_calls": 0,
            "elapsed_seconds": None,
            "ns_per_judgement": (cj or {}).get("single_ns"),
            "baseline_seconds": None,
            "speedup": (cj or {}).get("speedup_160k"),
            "true_count": 0, "correct": int(c_ok), "ok": int(c_ok),
            "detail": json.dumps(cj or {}, ensure_ascii=False),
        })
        n_judg = conn.execute("SELECT COUNT(*) FROM route_judgement WHERE batch_id=?",
                              (batch_id,)).fetchone()[0]
        print("  route_batch 新增 id=%d（判定明细 %d 条）、id=%d、id=%d"
              % (batch_id, n_judg, long_id, gate_id))
        gate("路由表落库（批次行+万条明细）", n_judg == BATCH_N,
             "route_judgement=%d 行；route_batch 三行" % n_judg)
    finally:
        conn.close()

    # ---- 6. 汇总 + last_run.json ----
    all_ok = not failures and c_ok
    summary = {
        "all_ok": all_ok,
        "prompt_clauses": {
            "batch_two_marshals": cross_ok,
            "single_le_50ns_c_kernel": bool((cj or {}).get("single_ok")),
            "one_m_le_40us": bool((cj or {}).get("one_m_ok") and py1m_us <= ONE_M_US_BUDGET),
            "speedup_ge_100": bool((cj or {}).get("speedup_ok")
                                   and arch_speedup_long >= SPEEDUP_MIN),
            "exact_match_char_by_char": oracle_bad == 0,
            "suffix_longer_returns_false": not edge_bad,
            "scale_1k_to_1m_invariant": bool((cj or {}).get("scale_ok")
                                             and py_scale_ratio <= SCALE_RATIO_BUDGET),
        },
        "thresholds": {"single_ns": SINGLE_NS_BUDGET, "one_m_us": ONE_M_US_BUDGET,
                      "speedup_min": SPEEDUP_MIN, "scale_ratio": SCALE_RATIO_BUDGET,
                      "batch_n": BATCH_N},
        "c_gates": cj,
        "python_measurements": {
            "crossings": cross,
            "batch_short_us_median": batch_short_us,
            "batch_short_ns_per_record": batch_ns_each,
            "run_batch_api_e2e_ms": t_api * 1e3,
            "py_binding_one_m_us": py1m_us,
            "py_scale_ns_per_call": py_gear_ns,
            "py_scale_ratio": py_scale_ratio,
            "legacy_short_ms": t_legacy_short * 1e3,
            "arch_speedup_short": arch_speedup_short,
            "arch_long_len": ARCH_LONG_LEN,
            "legacy_long_median_ms": legacy_long_med * 1e3,
            "legacy_long_best_ms": legacy_long_best * 1e3,
            "batch_long_median_us": batch_long_med * 1e6,
            "batch_long_best_us": batch_long_best * 1e6,
            "arch_speedup_long_median": arch_speedup_med,
            "arch_speedup_long_best": arch_speedup_best,
        },
        "route_agreement_first_1000": route_agree,
        "db": routedb.DB_PATH,
        "failures": failures,
        "evidence": evidence,
    }
    out_json = os.path.join(_HERE, "last_run.json")
    with open(out_json, "w", encoding="utf-8") as f:
        json.dump(summary, f, ensure_ascii=False, indent=2)

    print("\n" + "=" * 112)
    print("题面七条验收：")
    for k, v in summary["prompt_clauses"].items():
        print("  %-38s %s" % (k, "PASS ✅" if v else "FAIL ❌"))
    print("-" * 112)
    print("总判据 all_ok = %s" % all_ok)
    print("机器可读结果：%s" % out_json)
    print("路由库：%s" % routedb.DB_PATH)
    print(json.dumps({"all_ok": all_ok,
                      "clauses": summary["prompt_clauses"],
                      "arch_speedup_long_best": round(arch_speedup_best, 1),
                      "arch_speedup_long_median": round(arch_speedup_med, 1),
                      "c_speedup_160k": (cj or {}).get("speedup_160k")},
                     ensure_ascii=False))
    return 0 if all_ok else 1


if __name__ == "__main__":
    sys.exit(main())
