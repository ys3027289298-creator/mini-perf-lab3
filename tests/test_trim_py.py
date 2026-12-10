# -*- coding: utf-8 -*-
"""p3_trim 的 Python 侧验收：
  需求 1：整串恰好两次封送（encode 进 / 只解码中间段出）
  需求 4：结果与「只截取中间那段」完全一致
  需求 5：全空白串变成空串
  需求 6：去完之后原位置之外的内容不参与结果（返回串不含任何首尾空白，
          且与 Python 切片结果逐字符相同）
  另含随机串、Unicode、往返与长度对照。
"""
import ast
import inspect
import os
import random
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "python"))
import perf3

WS = " \t\n\v\f\r"


def _want(s):
    """只截取中间那段：在 Python 侧按同一空白定义两头剥掉。"""
    b, e = 0, len(s)
    while b < e and s[b] in WS:
        b += 1
    while e > b and s[e - 1] in WS:
        e -= 1
    return s[b:e]


def test_equivalence():
    cases = ["", " ", "   ", "\t\n\v\f\r", "a", " a", "a ", "  a b  ",
             "\t\n a \r\n", "a b c", " 北京 上海 ", " été ", "  ", "x" * 100]
    for c in cases:
        assert perf3.trim(c) == _want(c), c
        assert perf3.trim_len(c) == len(_want(c)), c
        # 结果里不残留首尾空白
        got = perf3.trim(c)
        assert not got or (got[0] not in WS and got[-1] not in WS)

    rng = random.Random(20261211)
    for _ in range(3000):
        s = "".join(rng.choice("ab中文 \t\n\v\f\r") for _ in range(rng.randrange(0, 120)))
        assert perf3.trim(s) == _want(s), repr(s)
        assert perf3.trim_len(s) == len(_want(s)), repr(s)
    print("equivalence with middle-slice: PASS")


def test_all_whitespace():
    for n in (0, 1, 2, 7, 1000, 100000):
        s = " " * n
        assert perf3.trim(s) == "", n
        assert perf3.trim_len(s) == 0, n
        s2 = "".join(WS[i % len(WS)] for i in range(n))
        assert perf3.trim(s2) == "", n
    print("all-whitespace -> empty: PASS")


def test_exactly_two_marshals():
    # 整串只经过两次封送，两条实现路径都要确认：
    #   原生扩展：C 直接在 str 的 UTF-8 缓冲上定边界，仅一次内容复制（构造结果）
    #   ctypes  ：1) 把指针 + 长度交给 C，2) 把中间段构造回 str
    # 两条都不经过 encod/decode 或 bytes 往返。用 AST 检查 Python 侧实现。
    class CallCounter(ast.NodeVisitor):
        def __init__(self):
            self.encode = 0
            self.decode = 0
            self.bytes_conv = 0
            self.names = []
            self.attrs = []

        def visit_Call(self, node):
            f = node.func
            if isinstance(f, ast.Attribute):
                self.attrs.append(f.attr)
                if f.attr in ("encode", "decode"):
                    setattr(self, f.attr, getattr(self, f.attr) + 1)
            elif isinstance(f, ast.Name):
                self.names.append(f.id)
                if f.id in ("bytes", "bytearray"):
                    self.bytes_conv += 1
            self.generic_visit(node)

    for fn, need_ptr, need_from in ((perf3.trim, False, False),
                                    (perf3._ctypes_trim, True, True)):
        cc = CallCounter()
        cc.visit(ast.parse(inspect.getsource(fn)))
        name = fn.__name__
        assert cc.encode == 0, "%s 内不应有 encode，实际 %d" % (name, cc.encode)
        assert cc.decode == 0, "%s 内不应有 decode，实际 %d" % (name, cc.decode)
        assert cc.bytes_conv == 0, "%s 内不应经 bytes 往返，实际 %d" % (name, cc.bytes_conv)
        if need_ptr:
            assert cc.names.count("_AsUTF8") == 1, cc.names
        if need_from:
            assert cc.names.count("_FromStringAndSize") == 1, cc.names

    assert perf3.trim("  a b  ") == "a b"
    assert perf3._ctypes_trim("  a b  ") == "a b"
    print("exactly two marshals (ptr in, one string out): PASS")


def test_length_path_matches():
    # 前端只读长度时走 trim_len：纯 ASCII 一次 FFI；含非 ASCII 与 trim 一致。
    rng = random.Random(7)
    for _ in range(500):
        n = rng.randrange(0, 80)
        s = "".join(rng.choice("ab中 \t\n") for _ in range(n))
        assert perf3.trim_len(s) == len(perf3.trim(s)), repr(s)
    print("trim_len == len(trim): PASS")


def test_ctypes_fallback_available():
    # 没有原生扩展时，ctypes 路径也必须语义一致（bench 里单独测量它）。
    for c in ("", " ", "  a b  ", "\t\nx\r", " 中文 ", " été "):
        assert perf3._ctypes_trim(c) == perf3.trim(c), c
    print("ctypes fallback agrees with trim(): PASS")


if __name__ == "__main__":
    test_equivalence()
    test_all_whitespace()
    test_exactly_two_marshals()
    test_length_path_matches()
    test_ctypes_fallback_available()
    print("\nALL PASS")
