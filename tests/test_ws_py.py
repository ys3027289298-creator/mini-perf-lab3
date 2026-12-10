# -*- coding: utf-8 -*-
"""空白压缩 Python 侧验收（正确性 + 封送结构 + 边界）。

直接运行：python3 -I tests/test_ws_py.py
也兼容 pytest（所有 test_* 函数无参数）。

判据对应任务书：
  * 结果与逐字符处理完全一致（三份独立 Python 参考 + 穷举 + 随机 fuzz）；
  * 首尾空白一起去掉；全空白 -> 空串；无空白 -> 原样；
  * 每条串只带一次封送：生产入口 AST 上恰好 1 次 encode / 1 次内核调用 /
    1 次 decode，运行时 C 内核账本 calls==1；
  * 命名别名与仓库既有 normalize_space 绑定都可用。
性能阈值在 bench/ws_acceptance.py 里按 min-of-N 测量。
"""
import ast
import inspect
import os
import random
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
PYDIR = os.path.join(ROOT, "python")
sys.path.insert(0, PYDIR)

import perf3  # noqa: E402
import ws_baseline as wb  # noqa: E402

WS_CHARS = " \t\n\r\v\f"
ALPHABET = "ab" + WS_CHARS


def check_eq_four_ways(s, label=""):
    """C 快路径（str / 原地绑定 / bytes）与三份 Python 参考全部一致。"""
    got = perf3.compress_ws(s)
    ref1 = wb.compress_ws_py(s)
    ref2 = wb.compress_ws_py_indexed(s)
    ref3 = wb.compress_ws_strip_collapse(s)
    assert got == ref1, f"compress_ws != char-by-char ref {label!r}: {got!r} != {ref1!r}"
    assert got == ref2, f"compress_ws != indexed ref {label!r}"
    assert got == ref3, f"compress_ws != split/join ref {label!r}"
    assert perf3.normalize_space(s) == ref1, f"normalize_space mismatch {label!r}"
    b = perf3.compress_ws_bytes(s)
    assert isinstance(b, bytes)
    assert b.decode("utf-8") == ref1, f"compress_ws_bytes mismatch {label!r}"
    return ref1


def test_known_vectors():
    cases = [
        ("", ""),
        ("   ", ""),
        ("\t\n\r\v\f ", ""),
        ("\t\t\t", ""),
        ("abc", "abc"),
        ("no whitespace here", "no whitespace here"),
        ("   hello", "hello"),
        ("hello   ", "hello"),
        ("  a   b  c ", "a b c"),
        ("a\t\nb\r\v\f", "a b"),
        ("x\ry", "x y"),
        ("  one\ttwo\nthree  ", "one two three"),
        ("a" * 1200, "a" * 1200),
        (" " * 1200, ""),
        ("  " + "x" * 1196 + "  ", "x" * 1196),
        # 非 ASCII 非空白字节必须原样保留（C ABI 按 UTF-8 字节处理）
        ("  éè  ", "éè"),
    ]
    for src, expect in cases:
        assert perf3.compress_ws(src) == expect, (src[:40], perf3.compress_ws(src), expect)
        check_eq_four_ways(src, f"vector:{src[:20]!r}")
    print("known vectors / extremes (1200 all-ws & no-ws & UTF-8): PASS")


def test_exhaustive_small():
    """字母表（2 个字母 + 6 种 ASCII 空白）上长度 0..4 全枚举。"""
    count = 0
    for length in range(0, 5):
        def rec(pos, acc):
            nonlocal count
            if pos == length:
                s = "".join(acc)
                check_eq_four_ways(s, f"exhaustive n={length}")
                count += 1
                return
            for ch in ALPHABET:
                acc.append(ch)
                rec(pos + 1, acc)
                acc.pop()
        rec(0, [])
    assert count == sum(len(ALPHABET) ** n for n in range(5))
    print(f"exhaustive enumeration {count} strings (len 0..4 over 8-char alphabet): PASS")


def test_random_fuzz():
    rng = random.Random(20261211)
    sizes = list(range(0, 80)) + [100, 255, 1000, 1200, 4096, 10000, 100000, 1_000_000]
    for n in sizes:
        if n <= 100000:
            s = "".join(rng.choice(ALPHABET + "XYZ019,.;:") for _ in range(n))
        else:
            # 1M 档用固定模式混合，保证覆盖且生成快
            block = "  k%d\t v\n" % rng.randrange(1000)
            s = (block * (n // len(block) + 1))[:n]
            s = "  " + s[: n - 4] + "\r\n  "
        check_eq_four_ways(s, f"fuzz n={n}")
    print("random fuzz sizes 0..100k plus 1M mixed block: PASS")


def test_marshal_structure_ast():
    """生产 str 入口的封送结构必须是：1 次 encode、1 次 C 内核调用、1 次 decode。"""

    class Counter(ast.NodeVisitor):
        def __init__(self):
            self.encode = 0
            self.decode = 0
            self.kernel_calls = 0

        def visit_Call(self, node):
            f = node.func
            if isinstance(f, ast.Attribute):
                if f.attr == "encode":
                    self.encode += 1
                if f.attr == "decode":
                    self.decode += 1
            # 直接调用 C 内核绑定（_WS / _WS_NIP / _WS_INPLACE 任一）
            if isinstance(f, ast.Name) and f.id in ("_WS", "_WS_NIP", "_WS_INPLACE"):
                self.kernel_calls += 1
            self.generic_visit(node)

    tree = ast.parse(inspect.getsource(perf3.compress_ws))
    cc = Counter()
    cc.visit(tree)
    assert cc.encode == 1, f"compress_ws encode 次数={cc.encode}（要求 1）"
    assert cc.decode == 1, f"compress_ws decode 次数={cc.decode}（要求 1）"
    assert cc.kernel_calls == 1, f"compress_ws 内核调用次数={cc.kernel_calls}（要求 1）"

    tree_b = ast.parse(inspect.getsource(perf3.compress_ws_bytes))
    cb = Counter()
    cb.visit(tree_b)
    assert cb.kernel_calls == 1, "compress_ws_bytes 必须恰好一次内核调用"
    assert cb.decode == 0, "bytes 入口不应做 decode"
    print("marshal structure (1 encode + 1 bulk C call + 1 decode; bytes path lean): PASS")


def test_kernel_call_ledger():
    """运行时核对：每条串一次生产调用，C 内核账本 calls 恰好 +1。"""
    s = "  a   b\tc\n  "
    perf3.ws_stats_reset()
    assert perf3.ws_stats()["calls"] == 0
    r = perf3.compress_ws(s)
    assert r == "a b c"
    st = perf3.ws_stats()
    assert st["calls"] == 1, st
    assert st["in_bytes"] == len(s.encode("utf-8")), st
    assert st["out_bytes"] == len(r.encode("utf-8")), st

    perf3.ws_stats_reset()
    perf3.compress_ws_bytes(s.encode("utf-8"))
    assert perf3.ws_stats()["calls"] == 1
    print("C kernel ledger calls==1 per string: PASS")


def test_aliases():
    assert perf3.compress_whitespace is perf3.compress_ws
    assert perf3.compress_space is perf3.compress_ws
    assert perf3.compress_whitespace("  x  ") == "x"
    print("naming aliases (compress_whitespace / compress_space): PASS")


def main():
    test_known_vectors()
    test_exhaustive_small()
    test_random_fuzz()
    test_marshal_structure_ast()
    test_kernel_call_ledger()
    test_aliases()
    print("\ntest_ws_py: ALL PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
