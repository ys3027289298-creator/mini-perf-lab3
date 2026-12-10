# -*- coding: utf-8 -*-
"""限段切分 python/perf3.py 的契约测试。

运行：
    python3 -I tests/test_split_limit.py
    python3 -m unittest tests.test_split_limit   # （在仓库根目录）

正确性 oracle 有两个互相独立的来源：
  1. Python 内建 ``str.split(sep, M-1)``（封顶语义的标准定义）；
  2. 本文件里最直白的“逐段取”循环 :func:`segment_by_segment`，
     不调用 perf3 的任何切分代码。
另外 C 侧 tests/test_split_limit.c 做了 70 余万项枚举/模糊对照。
"""
import ctypes
import itertools
import os
import random
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "python"))
import perf3  # noqa: E402


def segment_by_segment(s, sep, max_segments):
    """题面所说的“逐段取”：从左到右一个分隔符一个分隔符地取段。

    取满 M-1 个切点后，第 M 段直接取到串尾（剩余分隔符全部留下）。
    同时支持 str 与 bytes（bytes 时 sep 为 int 字节值）。
    """
    if max_segments < 1:
        raise ValueError("max_segments must be >= 1")
    if max_segments == 1:
        return [s]
    out = []
    start = 0
    cuts = 0
    for i in range(len(s)):
        if s[i] == sep:
            out.append(s[start:i])
            start = i + 1
            cuts += 1
            if cuts == max_segments - 1:
                out.append(s[start:])
                return out
    out.append(s[start:])
    return out


FIXED_STR_CASES = [
    ("", ",", 4, [""]),
    ("", ",", 1, [""]),
    ("a", ",", 4, ["a"]),
    ("abc", ",", 4, ["abc"]),
    ("a,b,c,d", ",", 4, ["a", "b", "c", "d"]),
    ("a,b,c,d,e", ",", 4, ["a", "b", "c", "d,e"]),
    ("a,b,c,d,e", ",", 3, ["a", "b", "c,d,e"]),
    ("a,b", ",", 4, ["a", "b"]),
    ("a,b", ",", 1, ["a,b"]),
    ("a,,b", ",", 2, ["a", ",b"]),
    (",a,b", ",", 2, ["", "a,b"]),
    ("a,b,", ",", 2, ["a", "b,"]),
    ("a,b,c,d,e,f", ",", 4, ["a", "b", "c", "d,e,f"]),
    ("a;b;c", ";", 2, ["a", "b;c"]),
    ("a|b|c|d", "|", 3, ["a", "b", "c|d"]),
    ("x\ny\nz", "\n", 2, ["x", "y\nz"]),
    ("  a , b  ", ",", 4, ["  a ", " b  "]),
    ("中文,报文,分段", ",", 2, ["中文", "报文,分段"]),
]


class TestFixedCases(unittest.TestCase):
    def test_fixed_str_cases(self):
        for s, sep, m, want in FIXED_STR_CASES:
            with self.subTest(s=s, m=m):
                got = perf3.split_limited(s, sep, m)
                self.assertEqual(got, want)
                self.assertEqual(got, s.split(sep, m - 1))
                self.assertEqual(got, segment_by_segment(s, sep, m))

    def test_unlimited_matches_plain_split(self):
        for s in ("a,b,c", "a,,b,", ",", ",,", "no-sep", ""):
            self.assertEqual(perf3.split_limited(s, ","), s.split(","))
            idx = perf3.split_index(s, ",")
            self.assertEqual(idx.to_list(), s.split(","))

    def test_bytes_path(self):
        cases = [
            (b"", 4, [b""]),
            (b"a,b,c,d,e", 4, [b"a", b"b", b"c", b"d,e"]),
            (b"a,,b", 2, [b"a", b",b"]),
            (b",a,b,", 3, [b"", b"a", b"b,"]),
            (b"\x00a\x00b", 1, [b"\x00a\x00b"]),
        ]
        for data, m, want in cases:
            with self.subTest(data=data, m=m):
                got = perf3.split_limited_bytes(data, b",", m)
                self.assertEqual(got, want)
                self.assertEqual(got, data.split(b",", m - 1))
                self.assertEqual(got, segment_by_segment(data, 44, m))

    def test_sep_int_form(self):
        self.assertEqual(perf3.split_limited_bytes(b"a:b:c", 58, 2),
                         [b"a", b"b:c"])
        idx = perf3.SplitIndex(b"a:b:c", 58, max_segments=3)
        self.assertEqual(idx.to_bytes_list(), [b"a", b"b", b"c"])


class TestExhaustive(unittest.TestCase):
    def test_all_binary_strings_length_0_8(self):
        # 字母表 {a, ','}：长度 0..8 全部串 × 上限 1..len+2
        checked = 0
        for length in range(9):
            for chars in itertools.product("a,", repeat=length):
                s = "".join(chars)
                for m in range(1, length + 3):
                    got = perf3.split_limited(s, ",", m)
                    ref = s.split(",", m - 1)
                    oro = segment_by_segment(s, ",", m)
                    self.assertEqual(got, ref, (s, m))
                    self.assertEqual(got, oro, (s, m))
                    checked += 1
        self.assertGreater(checked, 2000)

    def test_exhaustive_bytes_with_mixed_sep(self):
        # 字节字母表 {x, sep}，sep 取几个代表值
        for sep in (0x2C, 0x3B, 0x0A, 0x00, 0x7C):
            for length in range(7):
                for mask in range(1 << length):
                    data = bytes(sep if (mask >> i) & 1 else ord("x")
                                 for i in range(length))
                    for m in range(1, length + 2):
                        got = perf3.split_limited_bytes(data, sep, m)
                        self.assertEqual(got, data.split(bytes((sep,)), m - 1),
                                         (data, sep, m))


class TestFuzz(unittest.TestCase):
    def test_random_strings_and_caps(self):
        rng = random.Random(20261211)
        seps = [",", ";", "|", "\n", "\t", "~", "/"]
        for _ in range(3000):
            sep = rng.choice(seps)
            n = rng.randrange(0, 120)
            alpha = "ab中," + sep
            s = "".join(rng.choice(alpha) for _ in range(n))
            m = rng.randrange(1, n + 4)
            got = perf3.split_limited(s, sep, m)
            self.assertEqual(got, s.split(sep, m - 1), (s, sep, m))
            self.assertEqual(got, segment_by_segment(s, sep, m), (s, sep, m))

    def test_random_binary(self):
        rng = random.Random(424242)
        for _ in range(2000):
            sep = rng.randrange(256)
            n = rng.randrange(0, 300)
            data = bytes(rng.randrange(256) for _ in range(n))
            m = rng.randrange(1, n + 3)
            got = perf3.split_limited_bytes(data, sep, m)
            self.assertEqual(got, data.split(bytes((sep,)), m - 1))
            self.assertEqual(got, segment_by_segment(data, sep, m))


class TestCapTailAndReconstruction(unittest.TestCase):
    def test_tail_absorbs_all_remaining(self):
        for n_nat in (5, 40, 1000, 200000):
            s = ",".join("k%d" % i for i in range(n_nat))
            for m in (1, 2, 4, 40, n_nat, n_nat + 7):
                parts = perf3.split_limited(s, ",", m)
                self.assertEqual(len(parts), min(n_nat, m))
                self.assertEqual(parts, s.split(",", m - 1))
                # 用切点分隔符把段拼回必须等于原串（尾段内含剩余分隔符）
                self.assertEqual(",".join(parts), s)
        big = ",".join("k%d" % i for i in range(200000))
        tail = perf3.split_limited(big, ",", 4)[3]
        self.assertEqual(tail, ",".join("k%d" % i for i in range(3, 200000)))

    def test_index_lazy_access_matches_list(self):
        s = "a,b,c,d,e"
        idx = perf3.split_index(s, ",", 4)
        self.assertEqual(len(idx), 4)
        self.assertEqual(idx.offsets(), [1, 3, 5, 9])
        self.assertEqual([idx[i] for i in range(4)],
                         ["a", "b", "c", "d,e"])
        self.assertEqual(idx.segment_bytes(3), b"d,e")
        with self.assertRaises(IndexError):
            idx.segment(9)


class TestLargeEquivalence(unittest.TestCase):
    def test_200k_exact(self):
        n = 200000
        s = ",".join("k%d" % i for i in range(n))
        data = s.encode("utf-8")
        table = perf3.split_table(n)
        k = perf3.split_ends(data, 44, n, table)
        self.assertEqual(k, n)
        idx = perf3.SplitIndex(data, 44, max_segments=n, table=table,
                               _data_ready=True)
        parts = idx.to_bytes_list()
        self.assertEqual(len(parts), n)
        self.assertEqual(parts, data.split(b","))
        self.assertEqual(b",".join(parts), data)


class TestMarshalContract(unittest.TestCase):
    def test_one_ffi_call_per_split_with_full_string(self):
        calls = []
        raw = perf3._p3_split_limited_ends

        def counting(data, n, sep_b, m, table, cap):
            calls.append((data, n, sep_b, m, cap))
            return raw(data, n, sep_b, m, table, cap)

        perf3._p3_split_limited_ends = counting
        try:
            s = "k0,k1,k2,k3"
            idx = perf3.split_index(s, ",", 4)
            self.assertEqual(idx.to_list(), ["k0", "k1", "k2", "k3"])
        finally:
            perf3._p3_split_limited_ends = raw
        self.assertEqual(len(calls), 1)
        data, n, sep_b, m, cap = calls[0]
        self.assertIsInstance(data, bytes)
        self.assertEqual(n, len(s.encode()))
        self.assertEqual(n, 11)
        self.assertEqual(sep_b, 44)
        self.assertEqual((m, cap), (4, 4))

    def test_c_kernel_stats_count_real_calls(self):
        lib = perf3._LIB
        reset = lib.p3_split_limit_stats_reset
        stats = lib.p3_split_limit_stats
        reset.argtypes = []
        reset.restype = None
        stats.argtypes = [ctypes.POINTER(ctypes.c_uint64),
                          ctypes.POINTER(ctypes.c_uint64)]
        stats.restype = None
        reset()
        perf3.split_limited("stats,check,me", ",", 2)
        calls = ctypes.c_uint64(0)
        total = ctypes.c_uint64(0)
        stats(ctypes.byref(calls), ctypes.byref(total))
        self.assertEqual(calls.value, 1)
        self.assertEqual(total.value, len(b"stats,check,me"))

    def test_no_per_segment_ffi_in_new_path(self):
        # 新绑定模块里不应再出现逐段 ctypes 取值（旧 split 仍保留旧路径）。
        import inspect
        src = inspect.getsource(perf3.SplitIndex)
        self.assertNotIn("cast(", src)
        self.assertNotIn(".value", src)


class TestMemoryBudget(unittest.TestCase):
    def test_offset_table_budget_against_string_length(self):
        # 切分机制自身新增的缓冲只有偏移表：4 字节/段。
        # 题面硬指标：新增峰值 <= 1.5 * 串长（k%d 仓库基准构造）。
        for nseg in (4, 40, 2000, 20000, 200000):
            s = ",".join("k%d" % i for i in range(nseg))
            n = len(s.encode())
            table = perf3.split_table(nseg)
            table_bytes = ctypes.sizeof(table)
            self.assertEqual(table_bytes, 4 * nseg)
            self.assertLessEqual(table_bytes, int(1.5 * n) + 1,
                                 (nseg, n, table_bytes))

    def test_kernel_does_not_allocate_python_heap_per_segment(self):
        # 20 万段连续切分后 ctypes 表之外没有 Python 侧逐段对象残留由内核持有：
        # SplitIndex 只持有 data/table/n，结果列表由调用方物化。
        idx = perf3.split_index(",".join("k%d" % i for i in range(200000)),
                                ",", 200000)
        self.assertEqual(len(idx), 200000)
        self.assertEqual(set(idx.__slots__), {"data", "ends", "n",
                                               "max_segments"})


class TestApiSurface(unittest.TestCase):
    def test_aliases(self):
        self.assertEqual(perf3.split_n("a,b,c,d,e", ",", 4),
                         ["a", "b", "c", "d,e"])
        self.assertEqual(perf3.split_limited("a,b", ",", None), ["a", "b"])

    def test_validation(self):
        with self.assertRaises(ValueError):
            perf3.split_limited("a,b", ",,", 2)
        with self.assertRaises(ValueError):
            perf3.split_limited("a,b", ",", 0)
        with self.assertRaises(ValueError):
            perf3.sep_byte(256)
        with self.assertRaises(TypeError):
            perf3.split_limited(123, ",", 2)
        with self.assertRaises(TypeError):
            perf3.sep_byte(object())

    def test_avx_and_scalar_abi_parity(self):
        # 直接调 C 的标量参考入口，与公开分发入口（本机走 AVX2）对照。
        lib = perf3._LIB
        scalar = lib.p3_split_limited_ends_scalar
        scalar.restype = perf3._SZ
        pub = lib.p3_split_limited_ends
        pub.restype = perf3._SZ
        rng = random.Random(7)
        for _ in range(500):
            n = rng.randrange(0, 500)
            data = bytes(rng.randrange(256) for _ in range(n))
            sep = rng.randrange(256)
            m = rng.randrange(1, n + 3)
            t1 = perf3.split_table(m)
            t2 = perf3.split_table(m)
            k1 = pub(data, n, sep, m, t1, m)
            k2 = scalar(data, n, sep, m, t2, m)
            self.assertEqual(k1, k2)
            self.assertEqual([t1[i] for i in range(k1)],
                             [t2[i] for i in range(k2)])


if __name__ == "__main__":
    unittest.main(verbosity=2)
