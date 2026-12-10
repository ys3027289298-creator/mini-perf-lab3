# -*- coding: utf-8 -*-
"""
test_upper_py.py —— p3_upper 的 Python/ctypes 验收。

覆盖：
  1. 与逐字符转换（str.upper / bytes.upper）完全一致：
     边界串、随机 ASCII、1000..1e6 各档、0..255 全字节；
  2. 非 ASCII 字符串走 Unicode 回退（ß -> SS 等），语义不被字节内核改变；
  3. upper_batch 顺序/结果/空串/混合，C 账本“一批一次、段数、字节数”；
  4. upper_inplace 零拷贝原地语义；upper_batch_bytes / packed 入口；
  5. 三档内核（scalar/avx2/avx512）输出一致；
  6. 封送结构：upper 源码恰好一个编码点 + 一个解码点；
     批量运行时 C 调用计数为 1。
运行：python3 -I tests/test_upper_py.py
"""
import ast
import os
import random
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "python"))
import perf3  # noqa: E402

fails = 0


def check(cond, msg):
    global fails
    print(("  PASS " if cond else "  FAIL ") + msg)
    if not cond:
        fails += 1


def test_correctness_ascii():
    cases = ["", "a", "A", "ab", "abc", "hello world", "HELLO",
             "0123456789", "a_b-c.d/e:f,g", "   \t\n", "Z" * 1]
    for s in cases:
        check(perf3.upper(s) == s.upper(), f"case {s!r}")

    rng = random.Random(20261211)
    alphabet = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 ,.-_/:"
    for n in list(range(0, 80)) + [999, 1000, 1001, 1200, 1201, 24000,
                                   100000, 1_000_000]:
        s = "".join(rng.choice(alphabet) for _ in range(n))
        got = perf3.upper(s)
        check(got == s.upper() and len(got) == n, f"random ASCII n={n}")

    # 全字节 0..255（bytes 口径与 bytes.upper 的 ASCII 规则逐字节一致）
    raw = (bytes(range(256)) * 8)
    got = perf3.upper_bytes(raw)
    check(got == raw.upper() and len(got) == len(raw), "全 0..255 字节")
    check(perf3.upper_bytes(b"aZ9_") == b"AZ9_", "upper_bytes 基本用例")


def test_unicode_fallback():
    for s, want in [("Straße", "STRASSE"), ("é", "É"), ("ı", "I"),
                    ("İ", "İ"), ("café", "CAFÉ"), ("Ωmega", "ΩMEGA")]:
        check(perf3.upper(s) == want == s.upper(), f"Unicode 回退 {s!r} -> {want!r}")


def test_batch():
    perf3.upper_stats_reset()
    strings = ["alpha", "BETA", "Mix_123", "", "z" * 1200, "a" * 100000]
    out = perf3.upper_batch(strings)
    check(out == [s.upper() for s in strings], "upper_batch 结果与顺序")
    st = perf3.upper_stats()
    check(st["batch_calls"] == 1, f"整批一次 C 调用（账本 {st['batch_calls']}）")
    check(st["strings"] == len(strings), f"账本段数={st['strings']}")
    check(st["chars"] == sum(len(s) for s in strings), "账本字节数")

    # 空批
    check(perf3.upper_batch([]) == [], "空批返回 []")
    perf3.upper_stats_reset()
    perf3.upper_batch(["a", "b"])
    st = perf3.upper_stats()
    check(st["batch_calls"] == 1 and st["strings"] == 2, "第二批账本重新累计")

    # bytes 批量
    blobs = [b"abc", b"XYZ", b""]
    check(perf3.upper_batch_bytes(blobs) == [b"ABC", b"XYZ", b""],
          "upper_batch_bytes")

    # packed 入口
    pk = ["hello", "WORLD", "MiXeD", "x" * 1200]
    check(perf3.upper_batch_packed(pk) == [s.upper() for s in pk],
          "upper_batch_packed 结果")

    # 批量中混入非 ASCII：顺序与 Unicode 语义
    mixed = ["abc", "Straße", "Z"]
    check(perf3.upper_batch(mixed) == ["ABC", "STRASSE", "Z"],
          "批量混 Unicode 回退")


def test_inplace_zero_copy():
    ba = bytearray(b"hello 123")
    ret = perf3.upper_inplace(ba)
    check(ret is ba and bytes(ba) == b"HELLO 123", "upper_inplace 原地且返回同一缓冲")
    big = bytearray(b"a" * 1_000_000)
    perf3.upper_inplace(big)
    check(bytes(big) == b"A" * 1_000_000, "upper_inplace 1M")
    try:
        perf3.upper_inplace(b"not bytearray")
        check(False, "upper_inplace 拒绝非 bytearray")
    except TypeError:
        check(True, "upper_inplace 拒绝非 bytearray")


def test_cores_agree():
    s = "".join(chr(ord("a") + (i * 7 % 26)) + ("Z" if i % 3 == 0 else "?")
                for i in range(5000))
    base = s.upper()
    for core in ("scalar", "avx2", "avx512", "auto"):
        name = perf3.upper_core(core)
        got = perf3.upper(s)
        check(got == base, f"内核档位 {core}（实际 {name}）结果一致")
    check(perf3.upper_core() in ("scalar", "avx2", "avx512"), "查询实际内核名")


def test_marshal_structure_and_call_count():
    import inspect

    def sites(fn):
        tree = ast.parse(inspect.getsource(fn))
        enc = dec = 0
        for node in ast.walk(tree):
            if isinstance(node, ast.Call):
                if isinstance(node.func, ast.Name) and node.func.id == "bytearray" \
                        and len(node.args) >= 2:
                    enc += 1
                if isinstance(node.func, ast.Attribute) and node.func.attr == "decode":
                    dec += 1
        return enc, dec

    e, d = sites(perf3.upper)
    check(e == 1 and d == 1, f"upper 源码编码点={e} 解码点={d}（各 1）")
    e2, _ = sites(perf3.upper_batch)
    check(e2 == 1, f"upper_batch 源码每个串一个编码点（AST 计数 {e2}）")

    # 运行时：整批只过一次 ctypes 批量调用
    orig = perf3._U_BATCH
    calls = [0]

    class Wrap:
        def __call__(self, *a):
            calls[0] += 1
            return orig(*a)

    perf3._U_BATCH = Wrap()
    try:
        perf3.upper_batch(["one", "two", "three"])
    finally:
        perf3._U_BATCH = orig
    check(calls[0] == 1, f"一批 3 串只发起 1 次 C 批量调用（实测 {calls[0]}）")


def test_aliases():
    for name in ("toupper", "to_upper", "upper_str", "upper_text",
                 "toupper_all", "upper_all"):
        fn = getattr(perf3, name)
        check(fn("aBc") == "ABC", f"别名 perf3.{name} 可用")
    for name in ("upper_list", "batch_upper", "upper_many"):
        fn = getattr(perf3, name)
        check(fn(["a", "b"]) == ["A", "B"], f"批量别名 perf3.{name} 可用")


if __name__ == "__main__":
    print("== 正确性：ASCII / 全字节 / 大档 ==")
    test_correctness_ascii()
    print("\n== Unicode 回退 ==")
    test_unicode_fallback()
    print("\n== 批量 / 账本 ==")
    test_batch()
    print("\n== 零拷贝原地 ==")
    test_inplace_zero_copy()
    print("\n== 三档内核一致 ==")
    test_cores_agree()
    print("\n== 封送结构 / 调用计数 ==")
    test_marshal_structure_and_call_count()
    print("\n== 别名 ==")
    test_aliases()
    print()
    if fails:
        print(f"SOME FAILURE ({fails})")
        sys.exit(1)
    print("ALL PASS")
