# -*- coding: utf-8 -*-
"""marshal_check.py —— 验证“整串只过两次封送”。

动态计数（monkeypatch 绑定层的原生调用与 ctypes.string_at）：
  一次 tokx.tokenize / cut_blob：
    - 恰好 1 次 tkx_cut_blob 原生调用（整串 bytes 一次性入站）；
    - 恰好 1 次 ctypes.string_at 整块读回（整个结果块一次性出站），
      且读回长度就是 C 返回的块长度（>= 输入串长量级的自描述块）；
    - 段数从几十涨到几万，string_at 次数恒为 1（没有逐段 FFI）。

静态检查：python/tokx.py 的批量路径不使用 ctypes.cast / 逐段指针取值
（对照旧 python/perf3.py 的 split 是逐段 cast+decode）。

用 `python3 -I tests/marshal_check.py` 运行；失败退出码 1。
"""
import os
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.abspath(os.path.join(_HERE, "..", "python")))

import ctypes  # noqa: E402
import tokx  # noqa: E402

FAILS = 0
CHECKS = 0


def check(cond, msg):
    global CHECKS, FAILS
    CHECKS += 1
    if not cond:
        FAILS += 1
        print("  FAIL:", msg)


def run_counted(data, delims=b","):
    """跑一次 cut_blob，统计原生调用与整块读回次数/长度。"""
    native_calls = []
    read_sizes = []
    orig_native = tokx._native_cut_blob
    orig_string_at = ctypes.string_at

    def counting_native(d, db):
        h, length = orig_native(d, db)
        native_calls.append((len(d), len(db), length))
        return h, length

    def counting_string_at(ptr, size):
        read_sizes.append(size)
        return orig_string_at(ptr, size)

    tokx._native_cut_blob = counting_native
    ctypes.string_at = counting_string_at
    # tokx 模块内以 `ctypes.string_at` 属性方式查找，patch ctypes 模块即生效
    try:
        result = tokx.cut_blob(data, delims)
    finally:
        tokx._native_cut_blob = orig_native
        ctypes.string_at = orig_string_at
    return result, native_calls, read_sizes


def main():
    # 1) 小串：两次封送结构
    data = b"a,,b,c,,d" * 20
    r, nc, rs = run_counted(data)
    check(len(nc) == 1, "原生 cut_blob 调用次数=1（实际 %d）" % len(nc))
    check(len(rs) == 1, "string_at 整块读回次数=1（实际 %d）" % len(rs))
    check(nc and nc[0][0] == len(data), "入站整串长度=%d" % len(data))
    check(rs and rs[0] == nc[0][2], "出站读回长度 == C 块长度 %d" % (nc[0][2] if nc else -1))
    check(rs and rs[0] >= len(data), "结果块至少容纳头+偏移+载荷（%d >= %d）" % (rs[0], len(data)))
    check(r.w == len(tokx.tokenize_ref_bytes(data, b",")), "计数结果与参考一致")

    # 2) 大段数：封送次数不随词数增长
    N = 20000
    big = (" ".join("w%06d" % i for i in range(N))).encode()
    r2, nc2, rs2 = run_counted(big, b" ")
    check(len(nc2) == 1, "2 万词时原生调用仍为 1（实际 %d）" % len(nc2))
    check(len(rs2) == 1, "2 万词时整块读回仍为 1（实际 %d）" % len(rs2))
    check(r2.w == N, "2 万词结果词数正确（%d）" % r2.w)
    check(len(r2.words_bytes()) == N, "可在 Python 侧一次性切出 %d 个独立 bytes" % N)

    # 3) 高层 tokenize 同样是 1+1
    nc3, rs3 = [], []
    orig_native = tokx._native_cut_blob
    orig_sa = ctypes.string_at

    def cn(d, db):
        h, l = orig_native(d, db)
        nc3.append(1)
        return h, l

    def cs(p, n):
        rs3.append(n)
        return orig_sa(p, n)

    tokx._native_cut_blob = cn
    ctypes.string_at = cs
    try:
        words = tokx.tokenize("x,y,,z" * 50, ",")
    finally:
        tokx._native_cut_blob = orig_native
        ctypes.string_at = orig_sa
    check(len(nc3) == 1 and len(rs3) == 1, "tokenize 高层路径 1 次入站 + 1 次出站")
    check(words == tokx.tokenize_ref("x,y,,z" * 50, ","), "高层结果与参考一致")

    # 4) 静态：批量绑定里没有逐段 FFI
    tokx_src = open(os.path.join(_HERE, "..", "python", "tokx.py"), "r", encoding="utf-8").read()
    check("cast(" not in tokx_src, "tokx.py 不使用 ctypes.cast 逐段取指针")
    check(tokx_src.count("string_at") >= 1, "tokx.py 使用整块 string_at 读回")
    perf3_src = open(os.path.join(_HERE, "..", "python", "perf3.py"), "r", encoding="utf-8").read()
    check("ctypes.cast(arr[i]" in perf3_src or "cast(arr[i]" in perf3_src,
          "旧 perf3.split 保留逐段 cast 对照（基线未被偷偷改成批量）")

    print("marshal_check: %d checks, %d failures" % (CHECKS, FAILS))
    print("  一次切分的边界流量：1 次整串入站调用 + 1 次整块出站读回；"
          "20000 词时仍是 1+1。")
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
