#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
bench_replace_accept.py —— 全部替换任务的验收记分卡。

逐条核对任务书五项硬约束：
  C1  串里所有该字符（子串）都被换掉——三处命中必须三处全换，
      回归“只换第一个”的缺陷；
  C2  换完之后长度等于该有的长度（返回值与结果串一致，对齐
      Python str.replace oracle，含等长/变长/变短）；
  C3  换的比原串长时长度跟着变长（回归“变长后长度反而短了”）；
  C4  换的为空时长度变短，命中全部删掉（回归“换空长度没变”）；
  C5  性能：单次 <= 9 us、一千万字符 <= 900 ms。
      口径说明：ctypes 每次调用都有一次封送（百纳秒级），不能用来量内核；
      C5 以纯 C 微基准 tests/bench_replace_all.c 的 min 口径为准，本脚本
      解析其 REPLBENCH 输出行；另附 ctypes 端到端耗时作对照，不参与判定。

另跑 CZ：三万组随机差分（小字母表、from 1-3 字符、to 0-4 字符），
与 Python str.replace 逐字节对账。

运行：
    make                              # 先构建 build/plain 下的库与 C 测试/基准
    python3 -I bench/bench_replace_accept.py
产物：artifacts/acceptance_replace_all.json
"""
import ctypes
import json
import os
import random
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PYDIR = os.path.join(ROOT, "python")
BUILDDIR = os.path.join(ROOT, "build", "plain")
LIBPATH = os.path.join(BUILDDIR, "libperf3.so")
BENCHBIN = os.path.join(BUILDDIR, "bench_replace_all")
ARTDIR = os.path.join(ROOT, "artifacts")
os.makedirs(ARTDIR, exist_ok=True)

NS_BUDGET = 9000.0        # 单次 <= 9 us
BIG_MS_BUDGET = 900.0     # 一千万字符 <= 900 ms

if not os.path.exists(LIBPATH) or not os.path.exists(BENCHBIN):
    print("[accept] 未找到构建产物，先执行 make ...")
    subprocess.run(["make"], cwd=ROOT, check=True)
sys.path.insert(0, PYDIR)
import perf3  # noqa: E402

checks = []


def record(cid, name, ok, detail=""):
    checks.append({"id": cid, "name": name, "pass": bool(ok), "detail": detail})
    print("[%s] %-44s %s %s" % (cid, name, "PASS" if ok else "FAIL", detail))


def c_replace(s, old, new):
    """直接走 ctypes 绑定。"""
    return perf3.replace_all(s, old, new)


# ---------- C1：三处命中必须三处全换 ----------
c1_cases = [
    ("aXbXcX", "X", "Y", "aYbYcY"),
    ("XXX", "X", "Y", "YYY"),
    ("a-ab-ab-", "ab", "cd", "a-cd-cd-"),
    ("XaXaX", "X", "ab", "abaabaab"),
]
c1_ok = True
c1_detail = []
for s, old, new, want in c1_cases:
    out = c_replace(s, old, new)
    ok = out == want
    c1_ok &= ok
    c1_detail.append("%r->%r %s" % (s, out, "OK" if ok else "want %r" % (want,)))
record("C1", "所有该字符都被换掉（三处全换）", c1_ok, "; ".join(c1_detail))

# ---------- C2：长度等于该有的长度（对齐 str.replace，等长/变长/变短） ----------
c2_cases = [
    ("hello world", "o", "0"),
    ("aXbXcX", "X", "Y"),
    ("aXb", "X", "XYZ"),
    ("aXbXc", "X", ""),
    ("abc", "z", "Q"),
    ("abc", "", "Q"),       # from 为空：原样
    ("", "X", "Y"),
    ("aaa", "aa", "b"),     # 自重叠靠左：ba
    ("aaaaa", "aa", "b"),   # bba
    ("aXb", "X", "XY"),     # to 含 from：aXYb
]
c2_ok = True
c2_detail = []
for s, old, new in c2_cases:
    out = c_replace(s, old, new)
    want = s.replace(old, new) if old else s
    ok = out == want and len(out) == len(want)
    c2_ok &= ok
    if not ok:
        c2_detail.append("%r: got %r want %r" % (s, out, want))
record("C2", "换完长度等于该有的长度（对齐 str.replace）", c2_ok,
       "; ".join(c2_detail) if c2_detail else "%d 例全对" % len(c2_cases))

# ---------- C3：变长时长度跟着变长 ----------
c3_ok = True
c3_detail = []
for s, old, new in [("aXb", "X", "XYZ"), ("XaXaX", "X", "ab"),
                    ("ab", "ab", "abcd"), ("q" * 50, "q", "qqq")]:
    out = c_replace(s, old, new)
    want = s.replace(old, new)
    ok = out == want and len(out) == len(s) + s.count(old) * (len(new) - len(old))
    c3_ok &= ok
    c3_detail.append("len %d->%d %s" % (len(s), len(out), "OK" if ok else "漂移"))
record("C3", "换的更长时长度跟着变长", c3_ok, "; ".join(c3_detail))

# ---------- C4：换空时长度变短 ----------
c4_ok = True
c4_detail = []
for s, old in [("aXbXc", "X"), ("XXX", "X"), ("aYYbYYc", "YY"), ("q" * 50, "q")]:
    out = c_replace(s, old, "")
    want = s.replace(old, "")
    ok = out == want and len(out) == len(s) - s.count(old) * len(old)
    c4_ok &= ok
    c4_detail.append("len %d->%d %s" % (len(s), len(out), "OK" if ok else "没缩短"))
record("C4", "换的为空时长度变短", c4_ok, "; ".join(c4_detail))

# ---------- CZ：三万组随机差分 vs str.replace ----------
rng = random.Random(20261212)
ALPHA = "abX"
fuzz_ok = True
fuzz_n = 0
for _ in range(30000):
    s = "".join(rng.choice(ALPHA) for _ in range(rng.randrange(0, 40)))
    old = "".join(rng.choice(ALPHA) for _ in range(rng.randrange(1, 4)))
    new = "".join(rng.choice(ALPHA) for _ in range(rng.randrange(0, 5)))
    out = c_replace(s, old, new)
    want = s.replace(old, new)
    fuzz_n += 1
    if out != want:
        fuzz_ok = False
        print("  fuzz mismatch: s=%r old=%r new=%r out=%r want=%r"
              % (s, old, new, out, want))
        break
record("CZ", "随机差分 vs str.replace oracle (%d 例)" % fuzz_n, fuzz_ok)

# ---------- C5：解析纯 C 微基准 REPLBENCH 行 ----------
proc = subprocess.run([BENCHBIN], cwd=ROOT, capture_output=True, text=True)
print(proc.stdout, end="")
if proc.returncode != 0:
    print(proc.stderr, file=sys.stderr)
c5_ok = False
c5_detail = proc.stdout.strip().splitlines()[-1] if proc.stdout else "bench 未产出"
small_ns = None
big_ms = None
for line in proc.stdout.splitlines():
    if line.startswith("REPLBENCH summary:"):
        c5_ok = line.strip().endswith("ALL PASS")
    elif line.startswith("REPLBENCH small") and "min=" in line:
        ns = float(line.split("min=")[1].split("ns")[0].strip())
        small_ns = ns if small_ns is None else max(small_ns, ns)
    elif line.startswith("REPLBENCH 10M") and "min=" in line:
        ms = float(line.split("min=")[1].split("ms")[0].strip())
        big_ms = ms if big_ms is None else max(big_ms, ms)
record("C5", "单次<=9us 且 10M 字符<=900ms (纯C min口径)", c5_ok, c5_detail)

# ---------- 对照：ctypes 端到端（含封送），仅记录不判定 ----------
t0 = time.perf_counter()
for _ in range(100000):
    perf3.replace_all("aXbXcX", "X", "Y")
ctypes_us = (time.perf_counter() - t0) / 100000 * 1e6
print("[--] ctypes 端到端 10 万次: %.2f us/次 (含封送，仅对照)" % ctypes_us)

all_pass = all(c["pass"] for c in checks)
result = {
    "task": "replace_all-five-constraints",
    "budgets": {"ns_per_call": NS_BUDGET, "big_ms_10m_chars": BIG_MS_BUDGET},
    "all_pass": all_pass,
    "checks": checks,
    "small_worst_ns": small_ns,
    "big_worst_ms": big_ms,
    "ctypes_e2e_us_per_call": ctypes_us,
}
out_path = os.path.join(ARTDIR, "acceptance_replace_all.json")
with open(out_path, "w", encoding="utf-8") as f:
    json.dump(result, f, ensure_ascii=False, indent=2)
print("\n结果已写入 %s" % out_path)
print("总判定: %s" % ("ALL PASS" if all_pass else "FAIL"))
sys.exit(0 if all_pass else 1)
