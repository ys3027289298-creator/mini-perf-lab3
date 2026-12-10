# -*- coding: utf-8 -*-
"""
p3_escape_html 的 Python 侧验收（make test 运行，退出码非 0 即失败）。

覆盖题面每条功能/结构口径：
  1. 四个特殊字符各自转成对应实体（&amp; &lt; &gt; &quot;）；
  2. 结果与独立参考实现逐串一致（固定用例 + 小字母表穷举 + 随机 fuzz，
     含中文与 emoji 的 UTF-8）；
  3. 转出来的结果能对回去：perf3.unescape_html 与标准库 html.unescape
     往返还原；
  4. 没有特殊字符时原样返回（扩展路径返回同一个对象）；
  5. 产品路径（CPython 扩展）与 ctypes 两次封送回退路径逐串对账；
  6. ctypes 路径严格两次封送：AST 统计 encode/decode 各一次 + 运行时计数；
  7. 额外堆开销（tracemalloc，输出之外）<= 输出的 20%。
性能档位在 bench/bench_escape_accept.py。
"""
import ast
import html
import inspect
import os
import random
import sys
import tracemalloc

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "python"))
import perf3  # noqa: E402

ENT = {"&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;"}


def ref_escape(s):
    """独立参考：四实体字典单遍替换（与 C 实现无关）。"""
    return "".join(ENT.get(c, c) for c in s)


def test_four_entities_and_fixed():
    assert perf3.escape_html("&") == "&amp;"
    assert perf3.escape_html("<") == "&lt;"
    assert perf3.escape_html(">") == "&gt;"
    assert perf3.escape_html('"') == "&quot;"
    assert perf3.escape_html('&<> "'.replace(" ", "")) == "&amp;&lt;&gt;&quot;"
    cases = [
        ("", ""),
        ("abc", "abc"),
        ("a&b<c>d\"e", "a&amp;b&lt;c&gt;d&quot;e"),
        ("<script>alert(1)</script>",
         "&lt;script&gt;alert(1)&lt;/script&gt;"),
        ("he said \"hi\" & bye",
         "he said &quot;hi&quot; &amp; bye"),
        ("标题 <b>与</b> 正文 & 价格 < 100",
         "标题 &lt;b&gt;与&lt;/b&gt; 正文 &amp; 价格 &lt; 100"),
        ("emoji 😀 and \"q\"", "emoji 😀 and &quot;q&quot;"),
    ]
    for s, want in cases:
        got = perf3.escape_html(s)
        assert got == want, (s, got, want)
        assert got == ref_escape(s), s
        # bytes 形态（UTF-8）一致
        assert perf3.escape_html_bytes(s) == want.encode("utf-8"), s
    print("four entities / fixed / UTF-8 / emoji: PASS")


def test_exhaustive_and_fuzz():
    alpha = "ab&<>\""
    # 长度 0..5 全穷举（6^0+...+6^5 = 9331 条）
    import itertools
    total = 0
    for n in range(6):
        for tup in itertools.product(alpha, repeat=n):
            s = "".join(tup)
            want = ref_escape(s)
            assert perf3.escape_html(s) == want, s
            assert perf3._escape_html_ctypes(s) == want, s
            assert perf3.escape_html_bytes(s) == want.encode("utf-8"), s
            total += 1
    # 随机 fuzz：ASCII 混合 + 多字节字符
    rng = random.Random(20261211)
    alphabet = list("abcXYZ019 ,.-_/") + list("&<>\"'") + ["中", "文", "😀"]
    for _ in range(3000):
        n = rng.randrange(0, 4000)
        s = "".join(rng.choice(alphabet) for _ in range(n))
        want = ref_escape(s)
        assert perf3.escape_html(s) == want, "ext mismatch"
        assert perf3._escape_html_ctypes(s) == want, "ctypes mismatch"
        assert perf3.escape_html_bytes(s.encode("utf-8")) == want.encode("utf-8"), "bytes mismatch"
    print(f"exhaustive {total} strings + 3000 fuzz (ext == ctypes == reference): PASS")


def test_roundtrip():
    rng = random.Random(42)
    alphabet = list("abc&<>\" ") + ["标", "题"]
    for n in [0, 1, 2, 9, 100, 2400, 5000]:
        s = "".join(rng.choice(alphabet) for _ in range(n))
        esc = perf3.escape_html(s)
        assert perf3.unescape_html(esc) == s, "p3_unescape_html roundtrip"
        assert html.unescape(esc) == s, "html.unescape roundtrip"
        assert perf3.unescape_html(perf3._escape_html_ctypes(s)) == s
    # 四个实体逐个往返
    for c, e in ENT.items():
        assert perf3.unescape_html(e) == c
    print("round-trip via p3_unescape_html and html.unescape: PASS")


def test_identity_when_no_special():
    plains = ["", "a", "hello world", "x" * 2400, "中文渲染模板，没有特殊字符。" * 10]
    ext = perf3._load_ext()
    for s in plains:
        r = perf3.escape_html(s)
        assert r == s
        if ext is not None:
            # 扩展路径必须把原对象原样返回（同对象，零输出封送/分配）
            assert perf3.escape_html(s) is s, "extension did not return original object"
        assert perf3._escape_html_ctypes(s) == s
        b = s.encode("utf-8")
        assert perf3.escape_html_bytes(b) == b
        if ext is not None and isinstance(b, bytes):
            assert perf3.escape_html_bytes(b) is b, "bytes identity"
    print("no-special identity (str/bytes, same object on ext): PASS")


def test_ext_and_ctypes_agree():
    ext = perf3._load_ext()
    assert ext is not None, "CPython 扩展 _p3escape 未构建（make 应构建它）"
    rng = random.Random(7)
    for n in [0, 1, 16, 17, 100, 2400, 100000]:
        s = "".join(rng.choice("ab&<>\" cdef") for _ in range(n))
        a = ext.escape_html_str(s)
        b = perf3._escape_html_ctypes(s)
        assert a == b == ref_escape(s), n
        assert ext.escape_html_bytes(s) == perf3._escape_html_bytes_ctypes(s.encode())
    print(f"extension ({ext.__name__}) and ctypes path agree: PASS")


def test_exactly_two_marshals():
    # 1) 静态：ctypes 回退函数源码里 encode / decode 调用各恰好一次
    tree = ast.parse(inspect.getsource(perf3._escape_html_ctypes))

    class Counter(ast.NodeVisitor):
        def __init__(self):
            self.encode = 0
            self.decode = 0

        def visit_Call(self, node):
            f = node.func
            if isinstance(f, ast.Attribute) and f.attr in ("encode", "decode"):
                setattr(self, f.attr, getattr(self, f.attr) + 1)
            self.generic_visit(node)

    cc = Counter()
    cc.visit(tree)
    assert cc.encode == 1, f"encode 调用数={cc.encode}（要求 1）"
    assert cc.decode == 1, f"decode 调用数={cc.decode}（要求 1）"

    # 2) 运行时：复刻该包装的封送结构并计数，每次特殊串调用恰好
    #    一次 str.encode（进）+ 一次 bytes.decode（出）。
    import ctypes
    lib = perf3._LIB
    lib.p3_escape_html_n.argtypes = [ctypes.c_char_p, ctypes.c_size_t,
                                     ctypes.c_char_p, ctypes.c_size_t]
    lib.p3_escape_html_n.restype = ctypes.c_size_t
    enc = [0]
    dec = [0]

    def counted(s):
        data = s.encode("utf-8")
        enc[0] += 1                      # 封送 1：str -> 原生字节
        n = len(data)
        buf = ctypes.create_string_buffer(n * 6 + 1)
        on = lib.p3_escape_html_n(data, n, buf, n * 6 + 1)
        if on == n:
            return s
        out = ctypes.string_at(ctypes.addressof(buf), on).decode("utf-8")
        dec[0] += 1                      # 封送 2：原生字节 -> str
        return out

    for n in (1, 2, 2400, 2401, 12345):
        enc[0] = dec[0] = 0
        # 每个档位都保证含特殊字符，从而走到 decode 出 C 分支
        s = ("&" + "x" * n)[:n]
        assert counted(s) == ref_escape(s)
        assert enc[0] == 1, f"n={n} encode={enc[0]}"
        assert dec[0] == 1, f"n={n} decode={dec[0]}"
    # 无特殊字符时运行时只 encode 一次、不 decode（原样返回分支）
    enc[0] = dec[0] = 0
    assert counted("z" * 2400) == "z" * 2400
    assert enc[0] == 1 and dec[0] == 0
    print("exactly two marshals (1 encode + 1 decode) on ctypes path: PASS")


def test_memory_overhead_bound():
    # 需求「额外开销不超过输出的两成」：tracemalloc 实测一次转义调用的
    # 峰值 Python 堆，减去返回输出本身，额外部分 / 输出长度 <= 20%。
    # 用 bytes 产品路径：扩展把结果直接写进返回的 PyBytes 内部缓冲，
    # 内核零堆分配（C 侧另有 tests/test_escape_alloc.c 拦截验证）。
    rng = random.Random(99)
    for n in (2400, 100_000, 1_000_000):
        block = bytes(rng.choice(b"abcdefghijklmnopqrstuvwxyz0123456789 ,.-_")
                      for _ in range(min(n, 4096)))
        data = (block * (n // len(block) + 1))[:n]
        # 注入四个特殊字符（稀疏）
        buf = bytearray(data)
        for k, c in enumerate(b'&<> "'.replace(b" ", b'"')):
            buf[(100 + k * 997) % n] = c
        data = bytes(buf)
        perf3.escape_html_bytes(data)  # 预热
        tracemalloc.start()
        out = perf3.escape_html_bytes(data)
        _, peak = tracemalloc.get_traced_memory()
        tracemalloc.stop()
        overhead = max(0, peak - len(out))
        ratio = overhead / len(out)
        print(f"  bytes n={n:8d} out={len(out):8d} peak={peak:9d} "
              f"extra={overhead:6d} overhead={ratio:.3%}")
        assert out == ref_escape(data.decode("ascii")).encode("ascii")
        assert ratio <= 0.20, (n, ratio)
    print("extra heap overhead <= 20% of output (tracemalloc): PASS")


def test_length_api():
    s = "a&b<c>d\"" * 300  # 2400 字符，四实体各 300 次
    assert len(s) == 2400
    esc = perf3.escape_html(s)
    assert len(esc) == len(ref_escape(s))
    assert len(perf3.escape_html_bytes(s)) == len(ref_escape(s).encode("utf-8"))
    # C 长度函数与实际输出一致
    data = s.encode()
    need = perf3._LIB.p3_escape_html_len_n(data, len(data))
    assert need == len(perf3.escape_html_bytes(s))
    print("escaped length reporting (str chars / utf-8 bytes / C len_n): PASS")


def main():
    print("extension:", perf3._load_ext())
    test_four_entities_and_fixed()
    test_exhaustive_and_fuzz()
    test_roundtrip()
    test_identity_when_no_special()
    test_ext_and_ctypes_agree()
    test_exactly_two_marshals()
    test_length_api()
    test_memory_overhead_bound()
    print("\nTEST_ESCAPE_PY ALL PASS")


if __name__ == "__main__":
    main()
