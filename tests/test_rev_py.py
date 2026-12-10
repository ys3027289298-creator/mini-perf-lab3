# -*- coding: utf-8 -*-
"""
p3_strrev 的 Python 侧验收：
  需求 1：整串恰好两次封送（encode 进 / decode 出，各一次）
  需求 4：结果与原串逐字符相反
  需求 8：奇数、偶数长度都满足
另含随机串与往返（反转两次 == 原串）校验。
"""
import os
import random
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "python"))
import perf3


def test_correctness_parity():
    cases = ["", "a", "ab", "abc", "abcd", "abcde",
             "hello world", "abcdefghij", "0123456789"]
    for c in cases:
        assert perf3.rev(c) == c[::-1], c
        # 往返：反转两次还原
        assert perf3.rev(perf3.rev(c)) == c
    # 随机串，覆盖奇偶
    rng = random.Random(42)
    for n in list(range(0, 50)) + [1999, 2000, 2001, 99999, 100000]:
        s = "".join(rng.choice("abcXYZ019, ") for _ in range(n))
        assert perf3.rev(s) == s[::-1]
    print("correctness (even/odd, random, round-trip): PASS")


def test_exactly_two_marshals():
    # 内置 str/bytes 不可 monkeypatch，这里复刻 python/perf3.py 中 rev 的
    # 封送结构，用包装函数对 encode/decode 计数，验证每次反转：
    #   一次 str.encode（封送进 C）+ 一次 bytes.decode（封送出 C）。
    import ctypes
    lib = perf3._LIB
    enc = [0]
    dec = [0]

    def rev_counted(s):
        data = s.encode()          # 封送 1：Python str -> 原生字节
        enc[0] += 1
        buf = ctypes.create_string_buffer(data, len(data) + 1)
        lib.p3_strrev(buf)         # ctypes 只传指针，不复制字符串内容
        out = buf.value.decode()   # 封送 2：原生字节 -> Python str
        dec[0] += 1
        return out

    for n in (1, 2, 2000, 2001, 12345):
        enc[0] = dec[0] = 0
        s = "z" * n
        r = rev_counted(s)
        assert r == s[::-1]
        assert enc[0] == 1, f"n={n} encode 次数={enc[0]}（要求 1）"
        assert dec[0] == 1, f"n={n} decode 次数={dec[0]}（要求 1）"

    # 同时确认生产代码 rev() 内部确实是「encode 一次、decode 一次」。
    # 用 AST 精确统计方法调用，注释与字符串字面量都不会被计入。
    import ast
    import inspect

    class CallCounter(ast.NodeVisitor):
        def __init__(self):
            self.encode = 0
            self.decode = 0

        def visit_Call(self, node):
            f = node.func
            if isinstance(f, ast.Attribute) and f.attr in ("encode", "decode"):
                setattr(self, f.attr, getattr(self, f.attr) + 1)
            self.generic_visit(node)

    tree = ast.parse(inspect.getsource(perf3.rev))
    cc = CallCounter()
    cc.visit(tree)
    assert cc.encode == 1, f"encode 调用数={cc.encode}（要求 1）"
    assert cc.decode == 1, f"decode 调用数={cc.decode}（要求 1）"
    print("exactly two marshals (1 encode + 1 decode) per call: PASS")


def test_empty_and_single():
    assert perf3.rev("") == ""
    assert perf3.rev("x") == "x"
    print("empty / single char edge cases: PASS")


if __name__ == "__main__":
    test_correctness_parity()
    test_exactly_two_marshals()
    test_empty_and_single()
    print("\nALL PASS")
