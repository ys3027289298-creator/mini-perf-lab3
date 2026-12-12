#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
bench_pad_accept.py —— 左补零任务的验收记分卡。

逐条核对任务书五项硬约束（width=10、fill='0'）：
  C1 补完之后总长等于目标长度；
  C2 补的位置上全是零（且原数字整体保留在填充位之后）；
  C3 补完之后解析回来的数字等于原来那个——回归“三位补完解析小十倍、
     九位正常”的缺陷，三位/九位采样与全长度随机用例都要过；
  C4 原来够长（>= 目标长度）时原样返回；
  C5 性能：单次 <= 7 ns、一千万次 <= 75 ms。
     口径说明：ctypes 每次调用都有一次封送（百纳秒级），不能用来量内核；
     C5 以纯 C 微基准 tests/bench_pad_left.c 的 min 口径为准，本脚本解析
     其 PADBENCH 输出行；另附 ctypes 端到端耗时作对照，不参与判定。

运行：
    make
    python3 -I bench/bench_pad_accept.py
产物：artifacts/acceptance_pad_left.json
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
BENCHBIN = os.path.join(BUILDDIR, "bench_pad_left")
ARTDIR = os.path.join(ROOT, "artifacts")
os.makedirs(ARTDIR, exist_ok=True)

WIDTH = 10
NS_BUDGET = 7.0
TOTAL_MS_BUDGET = 75.0
ITERS = 10_000_000

if not os.path.exists(LIBPATH) or not os.path.exists(BENCHBIN):
    print("[accept] 未找到构建产物，先执行 make ...")
    subprocess.run(["make"], cwd=ROOT, check=True)
sys.path.insert(0, PYDIR)
import perf3  # noqa: E402

checks = []


def record(cid, name, ok, detail=""):
    checks.append({"id": cid, "name": name, "pass": bool(ok), "detail": detail})
    print("[%s] %-40s %s %s" % (cid, name, "PASS" if ok else "FAIL", detail))


def c_pad(s, width=WIDTH, fill="0"):
    """直接走 ctypes 绑定。"""
    return perf3.pad_left(s, width, fill)


# ---------- 任务书采样：三位与九位必须同时保值 ----------
samples = {"3": "123", "9": "123456789"}
c1_ok = c2_ok = c3_ok = True
c3_detail = []
for tag, s in samples.items():
    out = c_pad(s)
    orig = int(s)
    c1_ok &= len(out) == WIDTH
    pad = WIDTH - len(s)
    c2_ok &= out[:pad] == "0" * pad and out[pad:] == s
    back = int(out)
    ok3 = back == orig
    c3_ok &= ok3
    c3_detail.append("%s位: %s -> %s -> int=%d (orig=%d, %s)"
                     % (tag, s, out, back, orig, "OK" if ok3 else "漂移"))
record("C1", "补完总长等于目标长度(10)", c1_ok,
       "; ".join("%s->len=%d" % (t, len(c_pad(s))) for t, s in samples.items()))
record("C2", "补的位置全是零且原串整体保留", c2_ok)
record("C3", "解析回来等于原数字(回归小十倍)", c3_ok, "; ".join(c3_detail))

# ---------- C4：够长原样返回（等宽与超长，逐字节） ----------
c4_ok = True
c4_detail = []
for s in ("1234567890", "1234567890123", "0000000000"):
    out = c_pad(s)
    ok = out == s
    c4_ok &= ok
    c4_detail.append("%s -> %s" % (s, out))
record("C4", "够长时原样返回", c4_ok, "; ".join(c4_detail))

# ---------- 全长度 1..10 + 随机差分 oracle：Python 原生 zfill ----------
rng = random.Random(20261212)
fuzz_ok = True
fuzz_n = 0
for digits in range(1, 11):
    for _ in range(2000):
        s = "".join(str(rng.randrange(10)) for _ in range(digits))
        # 避免全零串 int 语义差异时的误判，int("000")==0 本就成立
        out = c_pad(s)
        want = s.zfill(WIDTH)
        fuzz_n += 1
        if out != want or int(out) != int(s) or len(out) != max(WIDTH, len(s)):
            fuzz_ok = False
            print("  fuzz mismatch: s=%r out=%r want=%r" % (s, out, want))
            break
# 非 '0' 填充符与自定义宽度
for _ in range(2000):
    n = rng.randrange(0, 12)
    s = "".join(str(rng.randrange(10)) for _ in range(n))
    width = rng.randrange(0, 16)
    fill = rng.choice("0* ")
    out = c_pad(s, width, fill)
    want = s.rjust(width, fill) if width > n else s
    fuzz_n += 1
    if out != want:
        fuzz_ok = False
        print("  fuzz mismatch: s=%r width=%d fill=%r out=%r want=%r"
              % (s, width, fill, out, want))
        break
# 空串
fuzz_ok &= c_pad("", 10, "0") == "0000000000"
record("CZ", "随机差分 vs str.rjust oracle (%d 例)" % fuzz_n, fuzz_ok)

# ---------- 输入不被非法改写：够长时缓冲 NUL 之后不动，靠 ASan/金丝雀在 C 测试里覆盖 ----------
# 这里补一条 Python 侧的不可变语义：短串多次补零幂等
idem_ok = c_pad(c_pad("123")) == c_pad("123")
record("CI", "重复补零幂等", idem_ok, c_pad("123"))

# ---------- C5：解析纯 C 微基准 PADBENCH 行 ----------
proc = subprocess.run([BENCHBIN], cwd=ROOT, capture_output=True, text=True)
print(proc.stdout, end="")
if proc.returncode != 0:
    print(proc.stderr, file=sys.stderr)
c5_ok = False
c5_detail = proc.stdout.strip().splitlines()[-1] if proc.stdout else "bench 未产出"
for line in proc.stdout.splitlines():
    if line.startswith("PADBENCH summary:"):
        c5_ok = line.strip().endswith("ALL PASS")
record("C5", "单次<=7ns 且 10M<=75ms (纯C min口径)", c5_ok, c5_detail)

# ---------- 对照：ctypes 端到端（含封送），仅记录不判定 ----------
t0 = time.perf_counter()
for _ in range(1_000_000):
    perf3.pad_left("123", WIDTH, "0")
ctypes_ns = (time.perf_counter() - t0) * 1e3
print("[--] ctypes 端到端 100 万次: %.2f ms (含封送，仅对照)" % ctypes_ns)

all_pass = all(c["pass"] for c in checks)
result = {
    "task": "pad_left-zero-width10",
    "width": WIDTH,
    "budgets": {"ns_per_call": NS_BUDGET, "total_ms_10m": TOTAL_MS_BUDGET,
                "iters": ITERS},
    "all_pass": all_pass,
    "checks": checks,
    "ctypes_e2e_ms_per_1m": ctypes_ns,
}
out_path = os.path.join(ARTDIR, "acceptance_pad_left.json")
with open(out_path, "w", encoding="utf-8") as f:
    json.dump(result, f, ensure_ascii=False, indent=2)
print("\n结果已写入 %s" % out_path)
print("总判定: %s" % ("ALL PASS" if all_pass else "FAIL"))
sys.exit(0 if all_pass else 1)
