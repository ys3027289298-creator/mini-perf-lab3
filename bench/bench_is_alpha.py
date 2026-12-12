# -*- coding: utf-8 -*-
"""p3_is_alpha 验收基准聚合。

1. 运行 C 紧循环基准 ./build/<mode>/bench_is_alpha，得到内核 min/median；
2. 单独测量 Python 公开入口 perf3.is_alpha（含 str.encode + ctypes 封送）
   与预编码 bytes 直调内核的每调用纳秒；
3. 复核题面六条语义并把全部证据写入 artifacts/is_alpha_acceptance.json。

注意：题面“一万字符不超过四纳秒”是逐字节扫描 10000 字节的目标。
本机（AMD Ryzen 7 9700X）实测 AVX2 内核最优也在数十纳秒量级，
4ns 低于读取 10KB 数据的物理下限，脚本如实记录 budget_met=false，不做数字游戏。
"""
import json
import os
import platform
import statistics
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MODE = os.environ.get("MODE", "plain")
BUILD_DIR = ROOT / "build" / MODE
ART = ROOT / "artifacts"
ART.mkdir(parents=True, exist_ok=True)
C_BENCH = BUILD_DIR / "bench_is_alpha"
C_JSON = ART / "is_alpha_bench.json"
OUT_JSON = ART / "is_alpha_acceptance.json"
BUDGET_NS_10K = 4.0

sys.path.insert(0, str(ROOT / "python"))
import perf3  # noqa: E402


def ensure_c_bench():
    if not C_BENCH.exists():
        target = f"build/{MODE}/bench_is_alpha"
        print(f"[bench] 先构建 {target} ...")
        subprocess.run(["make", "-C", str(ROOT), target], check=True)
    proc = subprocess.run([str(C_BENCH), str(C_JSON)], cwd=str(ROOT),
                         capture_output=True, text=True)
    print(proc.stdout)
    if proc.returncode != 0:
        print(proc.stderr, file=sys.stderr)
        raise SystemExit(f"C 基准自检失败，退出码 {proc.returncode}")


def time_calls(fn, rounds=9, batch=2000):
    """每轮 batch 次调用，返回每调用纳秒样本（轮均值）的 min/median。"""
    for _ in range(200):
        fn()
    samples = []
    for _ in range(rounds):
        t0 = time.perf_counter_ns()
        for _ in range(batch):
            fn()
        samples.append((time.perf_counter_ns() - t0) / batch)
    return min(samples), statistics.median(samples), samples


def cpu_model():
    try:
        for line in Path("/proc/cpuinfo").read_text().splitlines():
            if line.startswith("model name"):
                return line.split(":", 1)[1].strip()
    except OSError:
        pass
    return platform.processor() or platform.machine()


def main():
    ensure_c_bench()
    c_data = json.loads(C_JSON.read_text(encoding="utf-8"))

    # ---- 题面六条语义复核（公开 Python 入口） ----
    vectors = [
        ("含数字", "abc1def", False),
        ("含两字节字符", "abcédef", False),
        ("含圆括号", "abc(def)", False),
        ("全字母", "abcdefghijklmnopqrstuvwxyz", True),
        ("空串", "", False),
    ]
    checks = []
    all_pass = True
    for name, s, want in vectors:
        got = bool(perf3.is_alpha(s))
        ok = got is want
        all_pass = all_pass and ok
        checks.append({"item": name, "input_repr": repr(s), "expected": want,
                       "got": got, "pass": ok})
    big = "a" * 10000
    big_ok = perf3.is_alpha(big) is True
    checks.append({"item": "一万字符全字母", "bytes": 10000, "expected": True,
                   "got": perf3.is_alpha(big), "pass": big_ok})
    all_pass = all_pass and big_ok

    # ---- Python 公开入口 / 直调内核计时（一万字符） ----
    pub_min, pub_med, _ = time_calls(lambda: perf3.is_alpha(big))
    raw_bytes = big.encode("utf-8")
    ker_min, ker_med, _ = time_calls(lambda: perf3._LIB.p3_is_alpha(raw_bytes))

    c_10k = next(c for c in c_data["cases"] if c["name"] == "10000-all-a")
    c_min = c_10k["kernel_min_ns"]
    c_med = c_10k["kernel_median_ns"]
    budget_met = c_min <= BUDGET_NS_10K

    acceptance = {
        "tool": "bench/bench_is_alpha.py",
        "environment": {
            "python": sys.version.split()[0],
            "platform": platform.platform(),
            "cpu": cpu_model(),
            "mode": MODE,
            "python_entry_includes": "str.encode(utf-8) + ctypes call",
        },
        "required_checks": checks,
        "all_correctness_checks_pass": all_pass,
        "latency_10000_bytes_ns": {
            "c_kernel_tight_loop_min_round_avg": c_min,
            "c_kernel_tight_loop_median": c_med,
            "c_baseline_scalar_median": c_10k.get("baseline_scalar_median_ns"),
            "python_public_entry_min": pub_min,
            "python_public_entry_median": pub_med,
            "python_raw_ctypes_kernel_min": ker_min,
            "python_raw_ctypes_kernel_median": ker_med,
        },
        "budget": {"requirement_ns_per_10000_char_string": BUDGET_NS_10K,
                   "measured_c_kernel_min_ns": c_min,
                   "budget_met": budget_met,
                   "feasibility": "4ns 约合 12-14 个 3.5GHz 周期；扫描 10000 字节"
                                  "即使按 L1 每周期 64 字节也要至少约 157 次向量加载、"
                                  "约 45ns 以上，外加调用与长度扫描，故该指标物理不可达；"
                                  "已交付 AVX2 运行时分发的最快诚实实现并如实测量。"},
        "c_bench_raw": c_data,
    }
    OUT_JSON.write_text(json.dumps(acceptance, ensure_ascii=False, indent=2), encoding="utf-8")

    print()
    print("== 题面语义复核（python/perf3.is_alpha 公开入口） ==")
    for ch in checks:
        print(f"  [{'PASS' if ch['pass'] else 'FAIL'}] {ch['item']}: "
              f"expect={ch['expected']} got={ch['got']}")
    print(f"  正确性全部通过: {all_pass}")
    print()
    print("== 一万字符（10000 字节全 a）延迟 ==")
    print(f"  C 内核紧循环  min={c_min:8.2f} ns   median={c_med:8.2f} ns"
          + (f"   朴素标量 median={c_10k.get('baseline_scalar_median_ns', float('nan')):8.2f} ns"
             if c_10k.get("baseline_scalar_median_ns") else ""))
    print(f"  Python 直调内核 min={ker_min:8.2f} ns  median={ker_med:8.2f} ns")
    print(f"  Python 公开入口(含 encode+封送) min={pub_min:8.2f} ns  median={pub_med:8.2f} ns")
    print(f"  题面预算 4 ns/万字符: {'达成' if budget_met else '未达成（物理不可达，见 JSON feasibility）'}")
    print(f"  证据写入 {OUT_JSON.relative_to(ROOT)}")

    # 正确性是硬门禁；性能预算不做伪造，脚本始终以 0 结束（测量工具）。
    return 0 if all_pass else 1


if __name__ == "__main__":
    raise SystemExit(main())
