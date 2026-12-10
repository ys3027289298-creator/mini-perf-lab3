# -*- coding: utf-8 -*-
"""splitfast 的 Python 绑定差分测试。

对照基准是 Python 内建 ``bytes.split(sep)``（题面“与按分隔符逐段取
完全一致”的权威参考；它对单字节分隔符同样保留空段）。覆盖：
  * 小字母表全枚举（含连续/首尾分隔符、空串）；
  * 确定性随机文本与随机二进制（index/blob 两条长度口径路径）；
  * 2,000 / 200,000 段标准 20 字节密度负载；
  * OwnedSegments 经绑定单独释放某一段、其余段完好、close 不双重释放；
  * 旧 perf3.split 脚手架不回归。
可直接 ``python3 -I tests/test_split_py.py`` 或
``python3 -I -m unittest discover -s tests -p 'test_split_py.py'``。
"""
import os
import random
import sys
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "python"))

import splitfast  # noqa: E402
import perf3  # noqa: E402  （旧脚手架绑定，验证不回归）


def fixture_20byte(n: int) -> bytes:
    return ",".join("seg%017d" % i for i in range(n)).encode("ascii")


class Correctness(unittest.TestCase):
    def assertAllApisMatch(self, data: bytes, sep: int, *, owned: bool = True):
        ref = data.split(bytes([sep]))
        with splitfast.split_fast(data, sep) as idx:
            self.assertEqual(idx.count, len(ref))
            self.assertEqual(idx.to_list(), ref, "index mismatch")
        with splitfast.split_packed(data, sep) as blob:
            self.assertEqual(blob.count, len(ref))
            self.assertEqual(blob.to_list(), ref, "blob mismatch")
        if owned and all(b"\x00" not in p for p in ref):
            ow = splitfast.split_owned(data, sep)
            try:
                self.assertEqual(ow.count, len(ref))
                self.assertEqual(ow.to_list(), ref, "owned mismatch")
            finally:
                ow.close()

    def test_canonical_empty_segments(self):
        cases = [
            (b"", ord(","), [b""]),
            (b",", ord(","), [b"", b""]),
            (b",,", ord(","), [b"", b"", b""]),
            (b"a,", ord(","), [b"a", b""]),
            (b",a", ord(","), [b"", b"a"]),
            (b"a,,b", ord(","), [b"a", b"", b"b"]),
            (b"a,b,c,d", ord(","), [b"a", b"b", b"c", b"d"]),
            (b"x;y;", ord(";"), [b"x", b"y", b""]),
            (b"||", ord("|"), [b"", b"", b""]),
            (b"one|two|", ord("|"), [b"one", b"two", b""]),
            (b"no-sep", ord(","), [b"no-sep"]),
            (b"\n\n", ord("\n"), [b"", b"", b""]),
        ]
        for data, sep, ref in cases:
            self.assertEqual(data.split(bytes([sep])), ref)
            self.assertAllApisMatch(data, sep)

    def test_exhaustive_small_alphabet(self):
        for sep_char, alpha in ((",", b"a, "), (";", b"x;z"), ("|", b"p|q")):
            sep = ord(sep_char)
            for length in range(7):
                total = len(alpha) ** length
                for code in range(total):
                    x = code
                    buf = bytearray()
                    for _ in range(length):
                        buf.append(alpha[x % len(alpha)])
                        x //= len(alpha)
                    self.assertAllApisMatch(bytes(buf), sep)

    def test_random_text_and_binary(self):
        rnd = random.Random(20261211)
        for t in range(3000):
            sep = rnd.randrange(256)
            mode = t % 4
            n = rnd.randrange(0, 80)
            buf = bytearray()
            for _ in range(n):
                if mode == 0:
                    buf.append(rnd.randrange(256))           # 任意二进制
                elif mode == 1:
                    buf.append(sep if rnd.random() < 0.25 else rnd.randrange(65, 123))
                elif mode == 2:
                    buf.append(sep if rnd.random() < 0.5 else ord("x"))
                else:
                    buf.append(0 if rnd.random() < 0.2 else ord("q"))  # 含 NUL
            # 含 NUL 的用例不走 owned（C 字符串视图按 NUL 截断，属约定）
            self.assertAllApisMatch(bytes(buf), sep,
                                    owned=(b"\x00" not in bytes(buf)))

    def test_scale_2000_and_200000(self):
        for n in (2000, 200000):
            data = fixture_20byte(n)
            ref = data.split(b",")
            self.assertEqual(len(ref), n)
            with splitfast.split_fast(data, ",") as idx:
                self.assertEqual(idx.count, n)
                self.assertEqual(idx.to_list(), ref)
            with splitfast.split_packed(data, ",") as blob:
                self.assertEqual(blob.to_list(), ref)
            ow = splitfast.split_owned(data, ",")
            try:
                self.assertEqual(ow.segment_bytes(0), b"seg" + b"0" * 17)
                self.assertEqual(ow.segment_bytes(n - 1),
                                 ("seg%017d" % (n - 1)).encode())
            finally:
                ow.close()

    def test_owned_individual_release(self):
        ow = splitfast.split_owned(b"a,b,,c", ",")
        self.assertEqual(ow.to_list(), [b"a", b"b", b"", b"c"])
        # 单独释放第 1 段（"b"）
        ow.release(1)
        self.assertIn(1, ow._released)
        with self.assertRaises(RuntimeError):
            ow.segment_bytes(1)
        # 其余段完好
        self.assertEqual(ow.segment_bytes(0), b"a")
        self.assertEqual(ow.segment_bytes(2), b"")
        self.assertEqual(ow.segment_bytes(3), b"c")
        # 重复释放幂等
        ow.release(1)
        # close 对已释放槽位（NULL）安全，且不双重释放
        ow.close()
        self.assertTrue(ow._closed)

    def test_str_input_and_sep_forms(self):
        with splitfast.split_fast("a,b,,c", ",") as r:
            self.assertEqual(r.to_str_list(), ["a", "b", "", "c"])
        with splitfast.split_fast("a,b", ord(",")) as r:
            self.assertEqual(r.to_list(), [b"a", b"b"])
        with self.assertRaises(ValueError):
            splitfast.sep_byte("，")  # 多字节分隔符不在单字节内核范围

    def test_legacy_perf3_split_no_regression(self):
        # 旧脚手架绑定保持原有契约（cap=64 的演示接口）
        self.assertEqual(perf3.split("a,b,c", ","), ["a", "b", "c"])
        self.assertEqual(perf3.strlen("hello"), 5)


if __name__ == "__main__":
    unittest.main(verbosity=2)
