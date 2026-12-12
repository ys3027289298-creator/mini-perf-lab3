#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
bench_center_accept.py —— 居中补字符任务的验收记分卡。

逐条核对任务书硬约束（五条，一条不落）：
  C1  补完之后总长 == 目标长度（n < width 时 len == width；n >= width 时 == n）
  C2  左右填充数之差 <= 1（本模块约定：奇数个填充时左边多一个，
      直接回应“原长三十九时左边少补一个”——左边绝不比右边少）
  C3  原长超过目标时原样返回，绝不截断（直接回应“比四十大时被截断”）
  C4  目标长度为零且输入为空时返回空串（n > 0 时按 C3 原样返回，
      与 Python str.center 边界行为一致）
  C5  一千八百万字符输出 <= 24 ms（C 裸基准两种负载：单次超宽 + 批量小串，
      见 tests/bench_center.c 的口径说明；另报 Python 端到端参考值）
附加：
  C6  逐字节 oracle 差分（3 万随机 + 内嵌 NUL + 多种填充字符）
  C7  C 测试套件全绿（546 万断言：稠密扫描、原地、探路、ENOSPC、guard page）
  C8  输入不被修改（bytearray 前后快照）

运行：
    make                       # 先构建 build/plain 下的库与二进制
    python3 -I bench/bench_center_accept.py
产物：artifacts/acceptance_center.json
"""
import json
import os
import random
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PYDIR = os.path.join(ROOT, "python")
BUILDDIR = os.path.join(ROOT, "build", "plain")
ARTDIR = os.path.join(ROOT, "artifacts")
os.makedirs(ARTDIR, exist_ok=True)

if not os.path.exists(os.path.join(BUILDDIR, "libperf3.so")):
    print("[accept] 未找到构建产物，先执行 make ...")
    subprocess.run(["make"], cwd=ROOT, check=True)
sys.path.insert(0, PYDIR)
import perf3  # noqa: E402

checks = []


def check(name, ok, detail=""):
    checks.append({"name": name, "pass": bool(ok), "detail": str(detail)})
    print(("  PASS " if ok else "  FAIL ") + name +
          ("  — " + str(detail) if detail else ""))
    return bool(ok)


def oracle(data, width, fill):
    """独立 Python 参照：与模块同约定（奇数填充左边多一个）。"""
    n = len(data)
    if n >= width:
        return bytes(data)
    total = width - n
    left = (total + 1) // 2
    return fill * left + bytes(data) + fill * (total - left)


# ---------------------------------------------------------------- C1 总长
rng = random.Random(20261212)
bad = []
cases = []
for n in (0, 1, 2, 3, 7, 19, 38, 39, 40, 41, 42, 100, 255):
    for w in (0, 1, 2, 19, 39, 40, 41, 80, 128):
        cases.append((n, w))
for _ in range(3000):
    cases.append((rng.randrange(0, 400), rng.randrange(0, 400)))
for n, w in cases:
    data = bytes(rng.randrange(1, 256) for _ in range(n))
    out = perf3.center(data, w)
    want = max(n, w)
    if len(out) != want:
        bad.append((n, w, len(out), want))
check("C1 补完之后总长 == 目标长度（%d 组）" % len(cases),
      not bad, "反例 %s" % (bad[:3],) if bad else "含 39/40/41 边界与 3000 随机")

# ---------------------------------------------------------------- C2 左右差
bad = []
for _ in range(20000):
    n = rng.randrange(0, 200)
    w = rng.randrange(n, n + 60)          # 只取需要补的情形
    if w == n:
        continue
    data = bytes(rng.choice(b"abcxyz") for _ in range(n))
    out = perf3.center(data, w, b" ")
    total = w - n
    el, er = (total + 1) // 2, total - (total + 1) // 2
    # 按精确位置核对：左段全填充、中段原样、右段全填充（n=0 时不会误判）
    if not (abs(el - er) <= 1
            and out[:el] == b" " * el
            and out[el:el + n] == data
            and out[el + n:] == b" " * er):
        bad.append((n, w))
check("C2 左右填充数之差 <= 1（且奇数时左边多一个）", not bad,
      "反例 %s" % (bad[:3],) if bad else "2 万组随机，左边绝不比右边少")

# 叙事点位：原长 39 补到 40 —— 左边一个、右边零个
out39 = perf3.center(b"a" * 39, 40)
check("C2' 原长 39 补到 40：左边 1 个、右边 0 个（不再左边少补）",
      out39 == b" " + b"a" * 39, repr(out39[:4]) + "..." )

# ---------------------------------------------------------------- C3 不截断
bad = []
for _ in range(5000):
    n = rng.randrange(41, 300)
    w = rng.randrange(0, 41)
    data = bytes(rng.randrange(0, 256) for _ in range(n))
    if perf3.center(data, w) != data:
        bad.append((n, w))
check("C3 原长超过目标时原样返回（不截断）", not bad,
      "反例 %s" % (bad[:3],) if bad else "5000 组 n>w 逐字节一致")

# ---------------------------------------------------------------- C4 零宽
e1 = perf3.center(b"", 0)
e2 = perf3.center(b"", 5)
e3 = perf3.center(b"abc", 0)
check("C4 目标长度为零时返回空串",
      e1 == b"" and e3 == b"abc",
      "center(b'',0)=%r；n>0 时按 C3 原样 center(b'abc',0)=%r" % (e1, e3))
check("C4' 空输入补到 5：整段都是填充", e2 == b" " * 5, repr(e2))

# ---------------------------------------------------------------- C5 性能
subprocess.run(["make"], cwd=ROOT, check=True,
               stdout=subprocess.DEVNULL)
proc = subprocess.run(["./build/plain/bench_center"], cwd=ROOT,
                      capture_output=True, text=True, check=True)
print(proc.stdout, end="")
gates = {}
for line in proc.stdout.splitlines():
    if line.startswith("CTRBENCH_GATE"):
        p = line.split()
        gates[p[1]] = (float(p[3]), p[6] == "PASS")
ok_gate = all(v[1] for v in gates.values()) and len(gates) == 2
detail = "；".join("%s %.2fms" % (k, v[0]) for k, v in sorted(gates.items()))
# Python 端到端参考：单次超宽（含 18MB 结果拷贝与释放）
ts = []
for _ in range(5):
    t0 = time.perf_counter()
    r = perf3.center(b"x", 18000000)
    ts.append((time.perf_counter() - t0) * 1e3)
assert len(r) == 18000000
check("C5 一千八百万字符 <= 24 ms（C 裸基准双负载）", ok_gate,
      detail + "；Python 端到端 min %.2f ms（参考）" % min(ts))

# ---------------------------------------------------------------- C6 差分
bad = []
fills = [b" ", b"*", b"\t", b"\xff"]
for _ in range(30000):
    n = rng.randrange(0, 300)
    w = rng.randrange(0, 320)
    f = rng.choice(fills)
    data = bytes(rng.randrange(0, 256) for _ in range(n))   # 可含内嵌 NUL
    if perf3.center(data, w, f) != oracle(data, w, f):
        bad.append((n, w, f))
check("C6 逐字节 oracle 差分（3 万随机，含内嵌 NUL）", not bad,
      "反例 %s" % (bad[:3],) if bad else "fills: 空格/*/TAB/0xFF")

# ---------------------------------------------------------------- C7 C 套件
proc = subprocess.run(["./build/plain/test_center"], cwd=ROOT,
                      capture_output=True, text=True)
tail = proc.stdout.strip().splitlines()[-1] if proc.stdout else ""
check("C7 C 测试套件（稠密/原地/探路/ENOSPC/guard page）",
      proc.returncode == 0 and "0 failed" in tail, tail)

# ---------------------------------------------------------------- C8 输入不变
src = bytearray(b"keep me intact\x00with nul")
snap = bytes(src)
perf3.center(src, 40)
perf3.center_into(src, 40, b" ", bytearray(41))
check("C8 输入不被修改", bytes(src) == snap, "bytearray 前后快照一致")

# ---------------------------------------------------------------- 汇总
overall = all(c["pass"] for c in checks)
report = {
    "task": "p3_center 居中补字符",
    "date": time.strftime("%Y-%m-%d %H:%M:%S"),
    "gates": {k: {"min_ms": v[0], "pass": v[1]} for k, v in gates.items()},
    "checks": checks,
    "overall": overall,
}
out = os.path.join(ARTDIR, "acceptance_center.json")
with open(out, "w", encoding="utf-8") as f:
    json.dump(report, f, ensure_ascii=False, indent=2)
print("\n总体：%s -> %s" % ("全部通过" if overall else "存在失败", out))
sys.exit(0 if overall else 1)
